/*
 * Lunivect Platform - Linux Wayland core, outgoing DnD, unified hover-queue DnD receiver, and
 * legacy LNV_EVENT_DROP_* fallback (RFC-0026 §4.2, RFC-0040 PR #7).
 * SPDX-License-Identifier: MIT
 *
 * Threading & queue ownership:
 *   - Platform thread ONLY (default queue NULL, plus sel_queue for set_selection/init roundtrips
 *     and hover_queue during drag hover): registry, seat, pointer, keyboard, touch, wl_data_device,
 *     wl_data_offer, clipboard wl_data_source, clipboard send jobs, incoming DnD.
 *   - Background worker thread ONLY (private drag_queue): outgoing drag wl_data_source and its
 *     outgoing drag send jobs. Nothing else lives on the worker thread.
 *
 * During drag hover, wl_data_device + active offer move to hover_queue so lnv_wayland_hover_pump_
 * dispatches hover_queue BEFORE SDL_PollEvent and sends wl_data_offer.receive in wl_data_device.drop
 * BEFORE SDL destroys its duplicate offer (preventing data loss on wlroots/sway and KDE).
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "dbus_client_linux.h"
#include "platform_internal.h"
#include "wayland_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define LNV_WL_UNACKED_RELEASE_MS_              150LL
#define LNV_WL_DROP_FINISH_TIMEOUT_MS_          5000LL
#define LNV_WL_SEND_IDLE_TIMEOUT_MS_            5000LL
#define LNV_WL_PORTAL_TIMEOUT_MS_               1000LL
#define LNV_WL_WORKER_POLL_MS_                  10
#define LNV_WL_MAX_PENDING_OFFERS_              16u

#define LNV_WL_DND_EV_ENTER_                    (1u << 0)
#define LNV_WL_DND_EV_MOTION_                   (1u << 1)
#define LNV_WL_DND_EV_LEAVE_                    (1u << 2)
#define LNV_WL_DND_EV_DROP_                     (1u << 3)
#define LNV_WL_DND_EV_POST_DROP_LEAVE_          (1u << 4)
#define LNV_WL_DND_EV_ACTION_                   (1u << 5)

typedef struct LnvWlArray_ {
    size_t size;
    size_t alloc;
    void *data;
} LnvWlArray_;

typedef struct LnvWlMsg_ {
    const char *name;
    const char *signature;
    const struct wl_interface **types;
} LnvWlMsg_;

typedef struct LnvWlIface_ {
    const char *name;
    int version;
    int method_count;
    const LnvWlMsg_ *methods;
    int event_count;
    const LnvWlMsg_ *events;
} LnvWlIface_;

static const struct wl_interface *lnv_wl_act_null_types_[2] = {NULL, NULL};
static const struct wl_interface *lnv_wl_act_activate_types_[2] = {NULL, NULL};
static const LnvWlMsg_ lnv_wl_act_reqs_[] = {
    {"destroy", "", lnv_wl_act_null_types_},
    {"get_activation_token", "n", lnv_wl_act_null_types_},
    {"activate", "so", lnv_wl_act_activate_types_},
};
static const LnvWlIface_ lnv_wl_xdg_activation_iface_ = {
    "xdg_activation_v1", 1, 3, lnv_wl_act_reqs_, 0, NULL
};

#define LNV_WL_XDG_ACT_DESTROY_  0u
#define LNV_WL_XDG_ACT_ACTIVATE_ 2u

typedef struct LnvWlRegistryListener_ {
    void (*global)(void *data, struct wl_registry *reg, uint32_t name,
                   const char *iface, uint32_t version);
    void (*global_remove)(void *data, struct wl_registry *reg, uint32_t name);
} LnvWlRegistryListener_;

typedef struct LnvWlSeatListener_ {
    void (*capabilities)(void *data, struct wl_seat *seat, uint32_t caps);
    void (*name)(void *data, struct wl_seat *seat, const char *name);
} LnvWlSeatListener_;

typedef struct LnvWlPointerListener_ {
    void (*enter)(void *data, struct wl_pointer *ptr, uint32_t serial,
                  struct wl_surface *surface, lnv_wl_fixed_t_ sx, lnv_wl_fixed_t_ sy);
    void (*leave)(void *data, struct wl_pointer *ptr, uint32_t serial,
                  struct wl_surface *surface);
    void (*motion)(void *data, struct wl_pointer *ptr, uint32_t time,
                   lnv_wl_fixed_t_ sx, lnv_wl_fixed_t_ sy);
    void (*button)(void *data, struct wl_pointer *ptr, uint32_t serial,
                   uint32_t time, uint32_t button, uint32_t state);
    void (*axis)(void *data, struct wl_pointer *ptr, uint32_t time,
                 uint32_t axis, lnv_wl_fixed_t_ value);
    void (*frame)(void *data, struct wl_pointer *ptr);
    void (*axis_source)(void *data, struct wl_pointer *ptr, uint32_t src);
    void (*axis_stop)(void *data, struct wl_pointer *ptr, uint32_t time, uint32_t axis);
    void (*axis_discrete)(void *data, struct wl_pointer *ptr, uint32_t axis, int32_t disc);
    void (*axis_value120)(void *data, struct wl_pointer *ptr, uint32_t axis, int32_t v120);
    void (*axis_relative_direction)(void *data, struct wl_pointer *ptr, uint32_t axis, uint32_t dir);
} LnvWlPointerListener_;

typedef struct LnvWlKeyboardListener_ {
    void (*keymap)(void *data, struct wl_keyboard *kbd, uint32_t format, int32_t fd, uint32_t size);
    void (*enter)(void *data, struct wl_keyboard *kbd, uint32_t serial,
                  struct wl_surface *surface, LnvWlArray_ *keys);
    void (*leave)(void *data, struct wl_keyboard *kbd, uint32_t serial,
                  struct wl_surface *surface);
    void (*key)(void *data, struct wl_keyboard *kbd, uint32_t serial, uint32_t time,
                uint32_t key, uint32_t state);
    void (*modifiers)(void *data, struct wl_keyboard *kbd, uint32_t serial,
                      uint32_t mods_depressed, uint32_t mods_latched,
                      uint32_t mods_locked, uint32_t group);
    void (*repeat_info)(void *data, struct wl_keyboard *kbd, int32_t rate, int32_t delay);
} LnvWlKeyboardListener_;

typedef struct LnvWlTouchListener_ {
    void (*down)(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
                 struct wl_surface *surface, int32_t id, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y);
    void (*up)(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time, int32_t id);
    void (*motion)(void *data, struct wl_touch *touch, uint32_t time, int32_t id,
                   lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y);
    void (*frame)(void *data, struct wl_touch *touch);
    void (*cancel)(void *data, struct wl_touch *touch);
    void (*shape)(void *data, struct wl_touch *touch, int32_t id,
                  lnv_wl_fixed_t_ major, lnv_wl_fixed_t_ minor);
    void (*orientation)(void *data, struct wl_touch *touch, int32_t id, lnv_wl_fixed_t_ orient);
} LnvWlTouchListener_;

typedef struct LnvWlDataSourceListener_ {
    void (*target)(void *data, struct wl_data_source *src, const char *mime_type);
    void (*send)(void *data, struct wl_data_source *src, const char *mime_type, int32_t fd);
    void (*cancelled)(void *data, struct wl_data_source *src);
    void (*dnd_drop_performed)(void *data, struct wl_data_source *src);
    void (*dnd_finished)(void *data, struct wl_data_source *src);
    void (*action)(void *data, struct wl_data_source *src, uint32_t dnd_action);
} LnvWlDataSourceListener_;

typedef struct LnvWlDataOfferListener_ {
    void (*offer)(void *data, struct wl_data_offer *offer, const char *mime_type);
    void (*source_actions)(void *data, struct wl_data_offer *offer, uint32_t source_actions);
    void (*action)(void *data, struct wl_data_offer *offer, uint32_t dnd_action);
} LnvWlDataOfferListener_;

typedef struct LnvWlDataDeviceListener_ {
    void (*data_offer)(void *data, struct wl_data_device *dev, struct wl_data_offer *id);
    void (*enter)(void *data, struct wl_data_device *dev, uint32_t serial,
                  struct wl_surface *surface, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y,
                  struct wl_data_offer *id);
    void (*leave)(void *data, struct wl_data_device *dev);
    void (*motion)(void *data, struct wl_data_device *dev, uint32_t time,
                   lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y);
    void (*drop)(void *data, struct wl_data_device *dev);
    void (*selection)(void *data, struct wl_data_device *dev, struct wl_data_offer *id);
} LnvWlDataDeviceListener_;

typedef enum LnvWlSerialKind_ {
    LNV_WL_SERIAL_NONE_ = 0,
    LNV_WL_SERIAL_POINTER_ = 1,
    LNV_WL_SERIAL_TOUCH_ = 2
} LnvWlSerialKind_;

typedef struct LnvWlSendJob_ {
    int fd;
    uint8_t *bytes;
    size_t len;
    size_t off;
    int64_t deadline_ns;
    struct LnvWlSendJob_ *next;
} LnvWlSendJob_;

typedef struct LnvWlLazySend_ {
    int fd;
    char mime[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    struct LnvWlLazySend_ *next;
} LnvWlLazySend_;

typedef struct LnvWlSourceCtx_ {
    LnvWlDragState_ *owner;
    LnvDragShell_ *shell;
    uint32_t ddm_version;
    bool has_offer;
    bool target_accepted;
    LnvAtomicU32 drop_performed;
    bool saw_source_event;
    int64_t drop_finish_deadline_ns;
    LnvDragAction negotiated_action;
} LnvWlSourceCtx_;

/* Unified platform-thread hover/drop receiver shared by drop_in_wayland.c and legacy LNV_EVENT_DROP_*. */
typedef struct LnvWlDndRx_ {
    bool hover_active;
    uint32_t session_gen;
    uint32_t pending_events;
    bool stale_leave_pending;
    bool dropped;
    bool saw_leave_after_drop;

    uint32_t enter_serial;
    struct wl_surface *surface;
    lnv_wl_fixed_t_ x;
    lnv_wl_fixed_t_ y;
    LnvWlOffer_ *offer;

    /* Last accepted wire MIME for immediate wl_data_offer.receive inside wl_data_device.drop. */
    char accept_wire_mime[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    bool accept_is_own_session;

    /* Receive pipe started in wl_data_device.drop on hover_queue before SDL destroys its offer. */
    int early_fd;
    char early_wire_mime[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];

    /* Legacy LNV_EVENT_DROP_* state when data_device is held without set_drop_handler. */
    bool legacy_active;
    bool legacy_fetching;
    bool legacy_is_portal;
    bool legacy_is_uri_list;
    bool legacy_saw_leave;
    uint32_t legacy_wid;
    LnvUnixTypeKind_ legacy_text_kind;
    float legacy_x;
    float legacy_y;
    LnvWlOffer_ *legacy_offer;
    int legacy_fd;
    LnvUnixRecvBuf_ legacy_recv;
} LnvWlDndRx_;

struct LnvWlDragState_ {
    void *lib;
    LnvWlApi_ api;
    struct wl_display *dpy;
    int dpy_fd;
    uint32_t wake_type;

    /* Dedicated queues: drag_queue (worker thread ONLY), sel_queue & hover_queue (platform thread ONLY). */
    struct wl_event_queue *drag_queue;
    struct wl_event_queue *sel_queue;
    struct wl_event_queue *hover_queue;
    int drag_wake_pipe[2];
    int hover_wake_pipe[2];

    /* Default-queue Wayland globals & input devices (platform thread ONLY). */
    struct wl_registry *registry;
    struct wl_seat *seat;
    uint32_t seat_name;
    uint32_t seat_ver;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct wl_touch *touch;
    struct wl_data_device_manager *ddm;
    uint32_t ddm_name;
    uint32_t ddm_ver;
    struct wl_data_device *data_device;
    uint32_t keep_dd_mask;
    struct wl_compositor *compositor;
    uint32_t compositor_name;
    struct wl_shm *shm;
    uint32_t shm_name;
    void *activation;
    uint32_t activation_name;
    bool has_alpha_modifier;
    uint32_t alpha_modifier_name;
    bool has_color_manager;
    uint32_t color_manager_name;

    /* Platform-thread-only offers, clipboard sends, and unified incoming DnD state. */
    LnvWlOffer_ *pending_offers;
    uint32_t pending_offer_count;
    LnvWlOffer_ *sel_offer;
    LnvWlDropHooks_ drop_hooks;
    LnvWlDndRx_ rx;
    LnvWlSendJob_ *clip_send_jobs;
    int32_t extra_pending;

    /* Real input serials & focus (platform thread ONLY). */
    struct wl_surface *pointer_surface;
    struct wl_surface *kbd_surface;
    uint32_t pointer_buttons;
    uint32_t touch_count;
    LnvKeyMods kbd_mods;
    bool has_input_serial;
    uint32_t last_input_serial;
    LnvWlSerialKind_ serial_kind;
    bool has_serial;
    uint32_t serial_value;
    struct wl_surface *serial_surface;
    bool drag_active;
    bool drag_saw_leave;
    int64_t unacked_release_deadline_ns;

    /* Outgoing drag session & worker thread (drag_queue + drag_send_jobs ONLY; hooks stay NULL
     * until first lnv_wayland_start_drag_ so non-dragging apps dead-strip outgoing drag code). */
    void (*drag_out_pump)(LnvPlatform *p, LnvWlDragState_ *st);
    void (*drag_out_destroy)(LnvWlDragState_ *st);
    void (*drag_out_cancel_active)(LnvWlDragState_ *st);
    struct wl_data_source *active_source;
    LnvWlSourceCtx_ *active_src_ctx;
    struct wl_surface *icon_surface;
    struct wl_buffer *icon_buffer;
    LnvWlSendJob_ *drag_send_jobs;
    LnvMutex lazy_mu;
    bool lazy_mu_ok;
    LnvWlLazySend_ *lazy_head;
    LnvWlLazySend_ *lazy_tail;
    LnvWlSendJob_ *lazy_ready_head;
    LnvWlSendJob_ *lazy_ready_tail;
    uint32_t lazy_providing;
    LnvAtomicU32 has_lazy_work;
    LnvAtomicU32 lazy_make_files_pending;
    bool offer_gave_files;
    bool own_drop;
    LnvAtomicU32 has_drag_work;
    LnvThread *worker;
    bool worker_running;
    LnvAtomicU32 worker_stop;
};

static bool lnv_wl_load_sym_(void *lib, const char *name, void *out_ptr)
{
    void *sym = dlsym(lib, name);
    if (sym == NULL) return false;
    memcpy(out_ptr, &sym, sizeof(sym));
    return true;
}

static bool lnv_wl_load_api_(void *lib, LnvWlApi_ *api)
{
    void *opt_flags, *opt_fd, *opt_err, *opt_prep, *opt_prep_q, *opt_read, *opt_cancel;
    bool ok = lnv_wl_load_sym_(lib, "wl_display_create_queue", &api->display_create_queue) &&
              lnv_wl_load_sym_(lib, "wl_event_queue_destroy", &api->event_queue_destroy) &&
              lnv_wl_load_sym_(lib, "wl_display_roundtrip_queue", &api->display_roundtrip_queue) &&
              lnv_wl_load_sym_(lib, "wl_display_dispatch_pending", &api->display_dispatch_pending) &&
              lnv_wl_load_sym_(lib, "wl_display_dispatch_queue_pending", &api->display_dispatch_queue_pending) &&
              lnv_wl_load_sym_(lib, "wl_display_flush", &api->display_flush) &&
              lnv_wl_load_sym_(lib, "wl_proxy_create_wrapper", &api->proxy_create_wrapper) &&
              lnv_wl_load_sym_(lib, "wl_proxy_wrapper_destroy", &api->proxy_wrapper_destroy) &&
              lnv_wl_load_sym_(lib, "wl_proxy_set_queue", &api->proxy_set_queue) &&
              lnv_wl_load_sym_(lib, "wl_proxy_add_listener", &api->proxy_add_listener) &&
              lnv_wl_load_sym_(lib, "wl_proxy_get_version", &api->proxy_get_version) &&
              lnv_wl_load_sym_(lib, "wl_proxy_destroy", &api->proxy_destroy) &&
              lnv_wl_load_sym_(lib, "wl_proxy_marshal", &api->proxy_marshal) &&
              lnv_wl_load_sym_(lib, "wl_proxy_marshal_constructor_versioned",
                               &api->proxy_marshal_constructor_versioned);
    api->registry_iface = (const struct wl_interface *)dlsym(lib, "wl_registry_interface");
    api->seat_iface = (const struct wl_interface *)dlsym(lib, "wl_seat_interface");
    api->pointer_iface = (const struct wl_interface *)dlsym(lib, "wl_pointer_interface");
    api->keyboard_iface = (const struct wl_interface *)dlsym(lib, "wl_keyboard_interface");
    api->touch_iface = (const struct wl_interface *)dlsym(lib, "wl_touch_interface");
    api->ddm_iface = (const struct wl_interface *)dlsym(lib, "wl_data_device_manager_interface");
    api->dd_iface = (const struct wl_interface *)dlsym(lib, "wl_data_device_interface");
    api->ds_iface = (const struct wl_interface *)dlsym(lib, "wl_data_source_interface");
    api->do_iface = (const struct wl_interface *)dlsym(lib, "wl_data_offer_interface");
    api->compositor_iface = (const struct wl_interface *)dlsym(lib, "wl_compositor_interface");
    api->surface_iface = (const struct wl_interface *)dlsym(lib, "wl_surface_interface");
    api->region_iface = (const struct wl_interface *)dlsym(lib, "wl_region_interface");
    api->shm_iface = (const struct wl_interface *)dlsym(lib, "wl_shm_interface");
    api->shm_pool_iface = (const struct wl_interface *)dlsym(lib, "wl_shm_pool_interface");
    api->buffer_iface = (const struct wl_interface *)dlsym(lib, "wl_buffer_interface");
    opt_flags = dlsym(lib, "wl_proxy_marshal_flags");
    if (opt_flags != NULL) memcpy(&api->proxy_marshal_flags, &opt_flags, sizeof(opt_flags));
    opt_fd = dlsym(lib, "wl_display_get_fd");
    if (opt_fd != NULL) memcpy(&api->display_get_fd, &opt_fd, sizeof(opt_fd));
    opt_err = dlsym(lib, "wl_display_get_error");
    if (opt_err != NULL) memcpy(&api->display_get_error, &opt_err, sizeof(opt_err));
    opt_prep = dlsym(lib, "wl_display_prepare_read");
    if (opt_prep != NULL) memcpy(&api->display_prepare_read, &opt_prep, sizeof(opt_prep));
    opt_prep_q = dlsym(lib, "wl_display_prepare_read_queue");
    if (opt_prep_q != NULL) memcpy(&api->display_prepare_read_queue, &opt_prep_q, sizeof(opt_prep_q));
    opt_read = dlsym(lib, "wl_display_read_events");
    if (opt_read != NULL) memcpy(&api->display_read_events, &opt_read, sizeof(opt_read));
    opt_cancel = dlsym(lib, "wl_display_cancel_read");
    if (opt_cancel != NULL) memcpy(&api->display_cancel_read, &opt_cancel, sizeof(opt_cancel));
    return ok && api->registry_iface != NULL && api->seat_iface != NULL &&
           api->pointer_iface != NULL && api->touch_iface != NULL &&
           api->ddm_iface != NULL && api->dd_iface != NULL && api->ds_iface != NULL;
}

static int lnv_wl_add_listener_(const LnvWlApi_ *api, struct wl_proxy *proxy,
                                const void *listener, void *data)
{
    void (**impl)(void) = NULL;
    memcpy(&impl, &listener, sizeof(impl));
    return api->proxy_add_listener(proxy, impl, data);
}

static void lnv_wl_destroy_proxy_(const LnvWlApi_ *api, void *proxy, uint32_t destroy_opcode, uint32_t min_ver)
{
    struct wl_proxy *p = (struct wl_proxy *)proxy;
    uint32_t ver;
    if (p == NULL) return;
    ver = api->proxy_get_version(p);
    if (ver >= min_ver) {
        if (api->proxy_marshal_flags != NULL) {
            (void)api->proxy_marshal_flags(p, destroy_opcode, NULL, ver, LNV_WL_MARSHAL_FLAG_DESTROY_);
            return;
        }
        api->proxy_marshal(p, destroy_opcode);
    }
    api->proxy_destroy(p);
}

static void lnv_wl_offer_destroy_(const LnvWlApi_ *api, struct wl_data_offer *offer)
{
    if (offer != NULL) lnv_wl_destroy_proxy_(api, offer, LNV_WL_DATA_OFFER_DESTROY_, 1u);
}

static void lnv_wl_set_sdl_drops_(bool on)
{
    SDL_SetEventEnabled(SDL_EVENT_DROP_BEGIN, on);
    SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, on);
    SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, on);
    SDL_SetEventEnabled(SDL_EVENT_DROP_POSITION, on);
    SDL_SetEventEnabled(SDL_EVENT_DROP_COMPLETE, on);
}

static void lnv_wl_push_wake_(uint32_t wake_type)
{
    if (wake_type != 0u) {
        SDL_Event wakeEv;
        SDL_zero(wakeEv);
        wakeEv.type = wake_type;
        (void)SDL_PushEvent(&wakeEv);
    }
}

static void lnv_wl_complete_ctx_(LnvWlSourceCtx_ *ctx, LnvDragAction action, LnvResult res, bool accepted)
{
    uint32_t wake_type = 0u;
    if (ctx == NULL || ctx->shell == NULL) return;
    if (lnv_drag_shell_set_pending_complete_(ctx->shell, action, res, accepted, &wake_type)) {
        lnv_wl_push_wake_(wake_type);
    }
}

static void lnv_wl_refresh_drag_work_flag_(LnvWlDragState_ *st)
{
    bool busy = (st->active_src_ctx != NULL || st->drag_send_jobs != NULL);
    lnv_atomic_store_u32(&st->has_drag_work, busy ? 1u : 0u, LNV_ORDER_RELEASE);
}

/* ==== Async non-blocking send() pipe engine (used independently by drag worker & clipboard) === */

static int lnv_wl_write_chunk_nonblock_(int fd, const uint8_t *bytes, size_t len, size_t *io_off)
{
    sigset_t pipe_set, old_set;
    bool masked = false;
    int rc = 1;

    if (*io_off >= len) return 1;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set) == 0) masked = true;

    while (*io_off < len) {
        ssize_t n = write(fd, bytes + *io_off, len - *io_off);
        if (n > 0) {
            *io_off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            rc = 0;
            break;
        }
        rc = -1;
        break;
    }

    if (masked) {
        struct timespec zero;
        zero.tv_sec = 0;
        zero.tv_nsec = 0;
        (void)sigtimedwait(&pipe_set, NULL, &zero);
        (void)pthread_sigmask(SIG_SETMASK, &old_set, NULL);
    }
    return rc;
}

static bool lnv_wl_enqueue_send_to_(LnvWlSendJob_ **head, int fd, uint8_t *bytes, size_t len)
{
    size_t off = 0u;
    int flags, wr;
    if (fd < 0) {
        free(bytes);
        return false;
    }
    if (len == 0u || bytes == NULL) {
        free(bytes);
        (void)close(fd);
        return false;
    }
#ifdef F_SETPIPE_SZ
    (void)fcntl(fd, F_SETPIPE_SZ, 1 << 20);
#endif
    flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    wr = lnv_wl_write_chunk_nonblock_(fd, bytes, len, &off);
    if (wr == 0 && head != NULL) {
        LnvWlSendJob_ *job = (LnvWlSendJob_ *)calloc(1u, sizeof(LnvWlSendJob_));
        if (job != NULL) {
            job->fd = fd;
            job->bytes = bytes;
            job->len = len;
            job->off = off;
            job->deadline_ns = lnv_time_now_ns() + LNV_WL_SEND_IDLE_TIMEOUT_MS_ * LNV_NS_PER_MS;
            job->next = *head;
            *head = job;
            return true;
        }
    }
    free(bytes);
    (void)close(fd);
    return false;
}

static bool lnv_wl_step_send_list_(LnvWlSendJob_ **head)
{
    LnvWlSendJob_ **pp = head;
    int64_t now = lnv_time_now_ns();
    bool progressed = false;
    while (*pp != NULL) {
        LnvWlSendJob_ *job = *pp;
        size_t before = job->off;
        int wr = lnv_wl_write_chunk_nonblock_(job->fd, job->bytes, job->len, &job->off);
        if (job->off > before || wr == 1) progressed = true;
        if (wr == 0 && job->off > before) {
            job->deadline_ns = now + LNV_WL_SEND_IDLE_TIMEOUT_MS_ * LNV_NS_PER_MS;
        }
        if (wr != 0 || now >= job->deadline_ns) {
            *pp = job->next;
            (void)close(job->fd);
            free(job->bytes);
            free(job);
        } else {
            pp = &job->next;
        }
    }
    return progressed;
}

static void lnv_wl_free_send_list_(LnvWlSendJob_ **head)
{
    LnvWlSendJob_ *cur = *head;
    *head = NULL;
    while (cur != NULL) {
        LnvWlSendJob_ *next = cur->next;
        (void)close(cur->fd);
        free(cur->bytes);
        free(cur);
        cur = next;
    }
}

/* ==== wl_pointer / wl_keyboard / wl_touch listeners (default queue, platform thread ONLY) ==== */

static void lnv_wl_ptr_enter_(void *data, struct wl_pointer *ptr, uint32_t serial,
                              struct wl_surface *surface, lnv_wl_fixed_t_ sx, lnv_wl_fixed_t_ sy)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(ptr); LNV_UNUSED(sx); LNV_UNUSED(sy);
    st->pointer_surface = surface;
    st->has_input_serial = true;
    st->last_input_serial = serial;
}

static void lnv_wl_ptr_leave_(void *data, struct wl_pointer *ptr, uint32_t serial,
                              struct wl_surface *surface)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(ptr); LNV_UNUSED(serial);
    if (st->drag_active) {
        st->drag_saw_leave = true;
        st->unacked_release_deadline_ns = 0;
    }
    if (st->pointer_surface == surface) {
        st->pointer_surface = NULL;
        st->pointer_buttons = 0u;
        if (st->serial_kind == LNV_WL_SERIAL_POINTER_) {
            st->has_serial = false;
            st->serial_surface = NULL;
            st->serial_kind = LNV_WL_SERIAL_NONE_;
        }
    }
}

static void lnv_wl_ptr_motion_(void *d, struct wl_pointer *p, uint32_t t, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y)
{ LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(t); LNV_UNUSED(x); LNV_UNUSED(y); }

static void lnv_wl_ptr_button_(void *data, struct wl_pointer *ptr, uint32_t serial,
                               uint32_t time, uint32_t button, uint32_t state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(ptr); LNV_UNUSED(time); LNV_UNUSED(button);
    if (state == LNV_WL_POINTER_BTN_PRESSED_) {
        st->pointer_buttons++;
        st->has_serial = true;
        st->serial_kind = LNV_WL_SERIAL_POINTER_;
        st->serial_value = serial;
        st->serial_surface = st->pointer_surface;
        st->has_input_serial = true;
        st->last_input_serial = serial;
    } else {
        if (st->pointer_buttons > 0u) st->pointer_buttons--;
        if (st->pointer_buttons == 0u && st->serial_kind == LNV_WL_SERIAL_POINTER_) {
            st->has_serial = false;
            st->serial_surface = NULL;
            st->serial_kind = LNV_WL_SERIAL_NONE_;
        }
        if (st->drag_active && st->active_src_ctx != NULL && !st->drag_saw_leave &&
            lnv_atomic_load_u32(&st->active_src_ctx->drop_performed, LNV_ORDER_ACQUIRE) == 0u &&
            st->pointer_buttons == 0u && st->unacked_release_deadline_ns == 0) {
            st->unacked_release_deadline_ns = lnv_time_now_ns() + LNV_WL_UNACKED_RELEASE_MS_ * LNV_NS_PER_MS;
        }
    }
}

static void lnv_wl_ptr_axis_(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, lnv_wl_fixed_t_ v)
{ LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(t); LNV_UNUSED(a); LNV_UNUSED(v); }
static void lnv_wl_ptr_frame_(void *d, struct wl_pointer *p) { LNV_UNUSED(d); LNV_UNUSED(p); }
static void lnv_wl_ptr_axis_src_(void *d, struct wl_pointer *p, uint32_t s) { LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(s); }
static void lnv_wl_ptr_axis_stop_(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(t); LNV_UNUSED(a); }
static void lnv_wl_ptr_axis_disc_(void *d, struct wl_pointer *p, uint32_t a, int32_t n) { LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(a); LNV_UNUSED(n); }
static void lnv_wl_ptr_axis_v120_(void *d, struct wl_pointer *p, uint32_t a, int32_t n) { LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(a); LNV_UNUSED(n); }
static void lnv_wl_ptr_axis_dir_(void *d, struct wl_pointer *p, uint32_t a, uint32_t r) { LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(a); LNV_UNUSED(r); }

static const LnvWlPointerListener_ lnv_wl_pointer_listener_ = {
    lnv_wl_ptr_enter_, lnv_wl_ptr_leave_, lnv_wl_ptr_motion_, lnv_wl_ptr_button_,
    lnv_wl_ptr_axis_, lnv_wl_ptr_frame_, lnv_wl_ptr_axis_src_, lnv_wl_ptr_axis_stop_,
    lnv_wl_ptr_axis_disc_, lnv_wl_ptr_axis_v120_, lnv_wl_ptr_axis_dir_
};

static void lnv_wl_kbd_keymap_(void *data, struct wl_keyboard *kbd, uint32_t fmt, int32_t fd, uint32_t sz)
{
    LNV_UNUSED(data); LNV_UNUSED(kbd); LNV_UNUSED(fmt); LNV_UNUSED(sz);
    if (fd >= 0) (void)close((int)fd);
}

static void lnv_wl_kbd_enter_(void *data, struct wl_keyboard *kbd, uint32_t serial,
                              struct wl_surface *surface, LnvWlArray_ *keys)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(kbd); LNV_UNUSED(keys);
    st->kbd_surface = surface;
    st->has_input_serial = true;
    st->last_input_serial = serial;
}

static void lnv_wl_kbd_leave_(void *data, struct wl_keyboard *kbd, uint32_t serial,
                              struct wl_surface *surface)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(kbd); LNV_UNUSED(serial);
    if (st->kbd_surface == surface) st->kbd_surface = NULL;
}

static void lnv_wl_kbd_key_(void *data, struct wl_keyboard *kbd, uint32_t serial, uint32_t time,
                            uint32_t key, uint32_t state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(kbd); LNV_UNUSED(time); LNV_UNUSED(key); LNV_UNUSED(state);
    st->has_input_serial = true;
    st->last_input_serial = serial;
}

static void lnv_wl_kbd_mods_(void *data, struct wl_keyboard *kbd, uint32_t serial,
                             uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LnvKeyMods m = 0u;
    uint32_t eff = dep | lat;
    LNV_UNUSED(kbd); LNV_UNUSED(serial); LNV_UNUSED(lock); LNV_UNUSED(grp);
    if ((eff & 1u) != 0u) m |= LNV_MOD_SHIFT;
    if ((eff & 4u) != 0u) m |= LNV_MOD_CTRL;
    if ((eff & 8u) != 0u) m |= LNV_MOD_ALT;
    if ((eff & 64u) != 0u) m |= LNV_MOD_SUPER;
    st->kbd_mods = m;
}

static void lnv_wl_kbd_repeat_(void *d, struct wl_keyboard *k, int32_t r, int32_t dl)
{ LNV_UNUSED(d); LNV_UNUSED(k); LNV_UNUSED(r); LNV_UNUSED(dl); }

static const LnvWlKeyboardListener_ lnv_wl_keyboard_listener_ = {
    lnv_wl_kbd_keymap_, lnv_wl_kbd_enter_, lnv_wl_kbd_leave_,
    lnv_wl_kbd_key_, lnv_wl_kbd_mods_, lnv_wl_kbd_repeat_
};

static void lnv_wl_touch_down_(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
                               struct wl_surface *surface, int32_t id,
                               lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(touch); LNV_UNUSED(time); LNV_UNUSED(id); LNV_UNUSED(x); LNV_UNUSED(y);
    st->touch_count++;
    st->has_serial = true;
    st->serial_kind = LNV_WL_SERIAL_TOUCH_;
    st->serial_value = serial;
    st->serial_surface = surface;
    st->has_input_serial = true;
    st->last_input_serial = serial;
}

static void lnv_wl_touch_up_(void *data, struct wl_touch *touch, uint32_t serial,
                             uint32_t time, int32_t id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(touch); LNV_UNUSED(serial); LNV_UNUSED(time); LNV_UNUSED(id);
    if (st->touch_count > 0u) st->touch_count--;
    if (st->touch_count == 0u && st->serial_kind == LNV_WL_SERIAL_TOUCH_) {
        st->has_serial = false;
        st->serial_surface = NULL;
        st->serial_kind = LNV_WL_SERIAL_NONE_;
    }
    if (st->drag_active && st->active_src_ctx != NULL && !st->drag_saw_leave &&
        lnv_atomic_load_u32(&st->active_src_ctx->drop_performed, LNV_ORDER_ACQUIRE) == 0u &&
        st->touch_count == 0u && st->unacked_release_deadline_ns == 0) {
        st->unacked_release_deadline_ns = lnv_time_now_ns() + LNV_WL_UNACKED_RELEASE_MS_ * LNV_NS_PER_MS;
    }
}

static void lnv_wl_touch_motion_(void *d, struct wl_touch *tu, uint32_t tm, int32_t id,
                                 lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y)
{ LNV_UNUSED(d); LNV_UNUSED(tu); LNV_UNUSED(tm); LNV_UNUSED(id); LNV_UNUSED(x); LNV_UNUSED(y); }
static void lnv_wl_touch_frame_(void *d, struct wl_touch *tu) { LNV_UNUSED(d); LNV_UNUSED(tu); }

static void lnv_wl_touch_cancel_(void *data, struct wl_touch *touch)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(touch);
    st->touch_count = 0u;
    if (st->serial_kind == LNV_WL_SERIAL_TOUCH_) {
        st->has_serial = false;
        st->serial_surface = NULL;
        st->serial_kind = LNV_WL_SERIAL_NONE_;
    }
    if (st->drag_active) st->drag_saw_leave = true;
}

static void lnv_wl_touch_shape_(void *d, struct wl_touch *tu, int32_t id,
                                lnv_wl_fixed_t_ maj, lnv_wl_fixed_t_ min)
{ LNV_UNUSED(d); LNV_UNUSED(tu); LNV_UNUSED(id); LNV_UNUSED(maj); LNV_UNUSED(min); }
static void lnv_wl_touch_orient_(void *d, struct wl_touch *tu, int32_t id, lnv_wl_fixed_t_ ori)
{ LNV_UNUSED(d); LNV_UNUSED(tu); LNV_UNUSED(id); LNV_UNUSED(ori); }

static const LnvWlTouchListener_ lnv_wl_touch_listener_ = {
    lnv_wl_touch_down_, lnv_wl_touch_up_, lnv_wl_touch_motion_, lnv_wl_touch_frame_,
    lnv_wl_touch_cancel_, lnv_wl_touch_shape_, lnv_wl_touch_orient_
};

static void lnv_wl_seat_caps_(void *data, struct wl_seat *seat, uint32_t caps)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    uint32_t ver = st->api.proxy_get_version((struct wl_proxy *)seat);
    if ((caps & LNV_WL_SEAT_CAP_POINTER_) != 0u && st->pointer == NULL) {
        struct wl_proxy *p = (st->api.proxy_marshal_flags != NULL)
                                 ? st->api.proxy_marshal_flags((struct wl_proxy *)seat,
                                                               LNV_WL_SEAT_GET_POINTER_,
                                                               st->api.pointer_iface, ver, 0u, NULL)
                                 : st->api.proxy_marshal_constructor_versioned(
                                       (struct wl_proxy *)seat, LNV_WL_SEAT_GET_POINTER_,
                                       st->api.pointer_iface, ver, NULL);
        if (p != NULL) {
            st->pointer = (struct wl_pointer *)p;
            (void)lnv_wl_add_listener_(&st->api, p, &lnv_wl_pointer_listener_, st);
        }
    } else if ((caps & LNV_WL_SEAT_CAP_POINTER_) == 0u && st->pointer != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->pointer, LNV_WL_POINTER_RELEASE_, 3u);
        st->pointer = NULL;
        st->pointer_surface = NULL;
        st->pointer_buttons = 0u;
    }

    if ((caps & LNV_WL_SEAT_CAP_KEYBOARD_) != 0u && st->keyboard == NULL && st->api.keyboard_iface != NULL) {
        struct wl_proxy *p = (st->api.proxy_marshal_flags != NULL)
                                 ? st->api.proxy_marshal_flags((struct wl_proxy *)seat,
                                                               LNV_WL_SEAT_GET_KEYBOARD_,
                                                               st->api.keyboard_iface, ver, 0u, NULL)
                                 : st->api.proxy_marshal_constructor_versioned(
                                       (struct wl_proxy *)seat, LNV_WL_SEAT_GET_KEYBOARD_,
                                       st->api.keyboard_iface, ver, NULL);
        if (p != NULL) {
            st->keyboard = (struct wl_keyboard *)p;
            (void)lnv_wl_add_listener_(&st->api, p, &lnv_wl_keyboard_listener_, st);
        }
    } else if ((caps & LNV_WL_SEAT_CAP_KEYBOARD_) == 0u && st->keyboard != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->keyboard, LNV_WL_KEYBOARD_RELEASE_, 3u);
        st->keyboard = NULL;
        st->kbd_surface = NULL;
    }

    if ((caps & LNV_WL_SEAT_CAP_TOUCH_) != 0u && st->touch == NULL) {
        struct wl_proxy *p = (st->api.proxy_marshal_flags != NULL)
                                 ? st->api.proxy_marshal_flags((struct wl_proxy *)seat,
                                                               LNV_WL_SEAT_GET_TOUCH_,
                                                               st->api.touch_iface, ver, 0u, NULL)
                                 : st->api.proxy_marshal_constructor_versioned(
                                       (struct wl_proxy *)seat, LNV_WL_SEAT_GET_TOUCH_,
                                       st->api.touch_iface, ver, NULL);
        if (p != NULL) {
            st->touch = (struct wl_touch *)p;
            (void)lnv_wl_add_listener_(&st->api, p, &lnv_wl_touch_listener_, st);
        }
    } else if ((caps & LNV_WL_SEAT_CAP_TOUCH_) == 0u && st->touch != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->touch, LNV_WL_TOUCH_RELEASE_, 3u);
        st->touch = NULL;
        st->touch_count = 0u;
    }
}

static void lnv_wl_seat_name_(void *d, struct wl_seat *s, const char *n)
{ LNV_UNUSED(d); LNV_UNUSED(s); LNV_UNUSED(n); }

static const LnvWlSeatListener_ lnv_wl_seat_listener_ = {
    lnv_wl_seat_caps_, lnv_wl_seat_name_
};

/* ==== Platform-thread wl_data_offer & wl_data_device listeners (record-only, hover-queue) ===== */

void lnv_wl_core_offer_ref_(LnvWlOffer_ *o)
{
    if (o != NULL) o->ref_count++;
}

void lnv_wl_core_offer_destroy_proxy_(LnvWlOffer_ *o)
{
    if (o == NULL || o->proxy == NULL || o->st == NULL) return;
    lnv_wl_offer_destroy_(&o->st->api, o->proxy);
    o->proxy = NULL;
}

void lnv_wl_core_offer_unref_(LnvWlOffer_ *o)
{
    if (o == NULL) return;
    if (o->ref_count > 0u) o->ref_count--;
    if (o->ref_count == 0u) {
        lnv_wl_core_offer_destroy_proxy_(o);
        free(o);
    }
}

static void lnv_wl_offer_mime_(void *data, struct wl_data_offer *raw, const char *mime_type)
{
    LnvWlOffer_ *o = (LnvWlOffer_ *)data;
    LNV_UNUSED(raw);
    if (o == NULL || mime_type == NULL) return;
    if (o->raw_mime_count >= LNV_UNIX_MAX_RAW_TYPES_) return;
    o->raw_mime_count++;
    (void)lnv_unix_types_add_(&o->types, 0ull, mime_type, false);
}

static void lnv_wl_offer_source_actions_(void *data, struct wl_data_offer *raw, uint32_t source_actions)
{
    LnvWlOffer_ *o = (LnvWlOffer_ *)data;
    LNV_UNUSED(raw);
    if (o == NULL) return;
    o->source_actions = source_actions;
    o->has_source_actions = true;
}

static void lnv_wl_offer_action_(void *data, struct wl_data_offer *raw, uint32_t dnd_action)
{
    LnvWlOffer_ *o = (LnvWlOffer_ *)data;
    LNV_UNUSED(raw);
    if (o == NULL) return;
    if (o->dnd_action != dnd_action) {
        o->dnd_action = dnd_action;
        /* Re-ask OVER in the hover pump when compositor action changes (e.g. Shift held, KI-2405). */
        if (o->st != NULL && o->st->rx.offer == o && !o->st->rx.dropped &&
            o->st->drop_hooks.on_enter != NULL) {
            o->st->rx.pending_events |= LNV_WL_DND_EV_ACTION_;
            lnv_wl_push_wake_(o->st->wake_type);
        }
    }
}

static const LnvWlDataOfferListener_ lnv_wl_offer_listener_ = {
    lnv_wl_offer_mime_, lnv_wl_offer_source_actions_, lnv_wl_offer_action_
};

static LnvWlOffer_ *lnv_wl_pop_pending_offer_(LnvWlDragState_ *st, struct wl_data_offer *id)
{
    LnvWlOffer_ **pp;
    if (st == NULL || id == NULL) return NULL;
    for (pp = &st->pending_offers; *pp != NULL; pp = &(*pp)->next) {
        if ((*pp)->proxy == id) {
            LnvWlOffer_ *o = *pp;
            *pp = o->next;
            o->next = NULL;
            if (st->pending_offer_count > 0u) st->pending_offer_count--;
            return o;
        }
    }
    return NULL;
}

static void lnv_wl_move_offers_to_default_(LnvWlDragState_ *st, bool include_rx_offer)
{
    LnvWlOffer_ *it;
    for (it = st->pending_offers; it != NULL; it = it->next) {
        if (it->proxy != NULL) st->api.proxy_set_queue((struct wl_proxy *)it->proxy, NULL);
    }
    if (st->sel_offer != NULL && st->sel_offer->proxy != NULL) {
        st->api.proxy_set_queue((struct wl_proxy *)st->sel_offer->proxy, NULL);
    }
    if (include_rx_offer && st->rx.offer != NULL && st->rx.offer->proxy != NULL) {
        st->api.proxy_set_queue((struct wl_proxy *)st->rx.offer->proxy, NULL);
    }
    if (st->rx.legacy_offer != NULL && st->rx.legacy_offer->proxy != NULL) {
        st->api.proxy_set_queue((struct wl_proxy *)st->rx.legacy_offer->proxy, NULL);
    }
}

void lnv_wl_core_dnd_set_accept_(LnvWlDragState_ *st, LnvWlOffer_ *offer, uint32_t serial,
                                 const char *wire_mime, uint32_t wl_acts, uint32_t wl_pref,
                                 bool own_session)
{
    if (st == NULL) return;
    if (offer != NULL && offer == st->rx.offer) {
        const size_t len = wire_mime != NULL ? strlen(wire_mime) : 0u;
        st->rx.accept_is_own_session = own_session;
        /* A motion without a drop handler accepts the same again: `wire_mime` is the buffer itself then. */
        if (wire_mime == NULL || len > LNV_CLIPBOARD_MAX_MIME_LEN) st->rx.accept_wire_mime[0] = '\0';
        else memmove(st->rx.accept_wire_mime, wire_mime, len + 1u);
    }
    if (offer != NULL && offer->proxy != NULL && !offer->finished) {
        st->api.proxy_marshal((struct wl_proxy *)offer->proxy, LNV_WL_DATA_OFFER_ACCEPT_, serial, wire_mime);
        offer->accepted_valid = (wire_mime != NULL);
        if (st->api.proxy_get_version((struct wl_proxy *)offer->proxy) >= 3u) {
            st->api.proxy_marshal((struct wl_proxy *)offer->proxy, LNV_WL_DATA_OFFER_SET_ACTIONS_, wl_acts, wl_pref);
        }
        if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
    }
}

void lnv_wl_core_dnd_finish_offer_(LnvWlDragState_ *st, LnvWlOffer_ *offer, bool accepted)
{
    if (st == NULL || offer == NULL || offer->proxy == NULL || offer->finished) return;
    if (accepted && offer->accepted_valid &&
        st->api.proxy_get_version((struct wl_proxy *)offer->proxy) >= 3u) {
        if (!offer->has_source_actions || offer->dnd_action != LNV_WL_DND_ACTION_NONE_) {
            st->api.proxy_marshal((struct wl_proxy *)offer->proxy, LNV_WL_DATA_OFFER_FINISH_);
            offer->finished = true;
            if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
        }
    }
    lnv_wl_core_offer_destroy_proxy_(offer);
}

void lnv_wl_core_dnd_leave_hover_(LnvWlDragState_ *st, uint32_t session_gen)
{
    if (st == NULL || !st->rx.hover_active || st->rx.session_gen != session_gen) return;
    if (st->data_device != NULL) {
        st->api.proxy_set_queue((struct wl_proxy *)st->data_device, NULL);
    }
    lnv_wl_move_offers_to_default_(st, true);
    st->rx.hover_active = false;
    /* Drain hover_queue to empty: a new wl_data_device.enter may already be waiting there. */
    if (st->dpy != NULL && st->hover_queue != NULL) {
        while (st->api.display_dispatch_queue_pending(st->dpy, st->hover_queue) > 0) {
        }
        if (!st->rx.hover_active) lnv_wl_move_offers_to_default_(st, true);
    }
}

static void lnv_wl_dd_offer_(void *data, struct wl_data_device *dev, struct wl_data_offer *id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LnvWlOffer_ *o;
    LNV_UNUSED(dev);
    if (id == NULL) return;
    while (st->pending_offer_count >= LNV_WL_MAX_PENDING_OFFERS_ && st->pending_offers != NULL) {
        LnvWlOffer_ *old = st->pending_offers;
        st->pending_offers = old->next;
        old->next = NULL;
        st->pending_offer_count--;
        lnv_wl_core_offer_unref_(old);
    }
    o = (LnvWlOffer_ *)calloc(1u, sizeof(LnvWlOffer_));
    if (o == NULL) {
        lnv_wl_offer_destroy_(&st->api, id);
        return;
    }
    o->proxy = id;
    o->st = st;
    o->ref_count = 1u;
    lnv_unix_types_init_(&o->types);
    (void)lnv_wl_add_listener_(&st->api, (struct wl_proxy *)id, &lnv_wl_offer_listener_, o);
    if (st->pending_offers == NULL) {
        st->pending_offers = o;
    } else {
        LnvWlOffer_ *tail = st->pending_offers;
        while (tail->next != NULL) tail = tail->next;
        tail->next = o;
    }
    st->pending_offer_count++;
}

/* Picks the legacy drop MIME (portal file transfer > text/uri-list > plain UTF-8 text; COPY only). */
static const LnvUnixTypeEntry_ *lnv_wl_pick_legacy_mime_(const LnvUnixTypeList_ *types, bool allow_portal,
                                                         bool *out_is_portal, bool *out_is_uri)
{
    const LnvUnixTypeEntry_ *e;
    *out_is_portal = false;
    *out_is_uri = false;
    if (types == NULL) return NULL;
    if (allow_portal) {
        e = lnv_unix_types_find_(types, "application/vnd.portal.filetransfer");
        if (e == NULL) e = lnv_unix_types_find_(types, "application/vnd.portal.files");
        if (e != NULL) {
            *out_is_portal = true;
            return e;
        }
    }
    e = lnv_unix_types_find_(types, "text/uri-list");
    if (e != NULL) {
        *out_is_uri = true;
        return e;
    }
    return lnv_unix_types_best_text_(types);
}

static void lnv_wl_dd_enter_(void *data, struct wl_data_device *dev, uint32_t serial,
                             struct wl_surface *surface, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y,
                             struct wl_data_offer *id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LnvWlOffer_ *o = lnv_wl_pop_pending_offer_(st, id);
    LNV_UNUSED(dev);
    if (o == NULL && id != NULL && st->rx.offer != NULL && st->rx.offer->proxy == id) {
        o = st->rx.offer;
        lnv_wl_core_offer_ref_(o);
    }
    /* Overlapping drag while legacy fetch is active: decline without clobbering active fetch. */
    if (st->drop_hooks.on_enter == NULL && st->rx.legacy_fetching) {
        if (o != NULL) {
            lnv_wl_core_dnd_set_accept_(st, o, serial, NULL, 0u, 0u, false);
            lnv_wl_core_offer_unref_(o);
        }
        return;
    }
    if (st->rx.offer != NULL) {
        if (!st->rx.dropped) st->rx.stale_leave_pending = true;
        lnv_wl_core_offer_unref_(st->rx.offer);
        st->rx.offer = NULL;
    }
    if (st->rx.early_fd >= 0) {
        (void)close(st->rx.early_fd);
        st->rx.early_fd = -1;
    }
    st->rx.early_wire_mime[0] = '\0';
    st->rx.accept_wire_mime[0] = '\0';
    st->rx.accept_is_own_session = false;
    st->rx.dropped = false;
    st->rx.saw_leave_after_drop = false;
    st->rx.enter_serial = serial;
    st->rx.surface = surface;
    st->rx.x = x;
    st->rx.y = y;
    st->rx.offer = o;
    st->rx.session_gen++;
    st->rx.pending_events = LNV_WL_DND_EV_ENTER_;

    /* Move wl_data_device and active offer onto hover_queue so our drop/receive runs BEFORE SDL. */
    if (st->hover_queue != NULL && st->data_device != NULL && o != NULL && o->proxy != NULL) {
        st->api.proxy_set_queue((struct wl_proxy *)st->data_device, st->hover_queue);
        st->api.proxy_set_queue((struct wl_proxy *)o->proxy, st->hover_queue);
        st->rx.hover_active = true;
    }

    if (st->drop_hooks.on_enter == NULL && o != NULL) {
        bool is_portal = false, is_uri = false;
        const LnvUnixTypeEntry_ *e = lnv_wl_pick_legacy_mime_(&o->types, true, &is_portal, &is_uri);
        st->rx.legacy_is_portal = is_portal;
        st->rx.legacy_is_uri_list = is_uri;
        st->rx.legacy_text_kind = (e != NULL) ? e->kind : LNV_UNIX_TYPE_TEXT_UTF8_;
        if (e != NULL) {
            lnv_wl_core_dnd_set_accept_(st, o, serial, e->wire_name,
                                        LNV_WL_DND_ACTION_COPY_, LNV_WL_DND_ACTION_COPY_, false);
        } else {
            lnv_wl_core_dnd_set_accept_(st, o, serial, NULL, 0u, 0u, false);
        }
    }
    lnv_wl_push_wake_(st->wake_type);
}

static void lnv_wl_dd_motion_(void *data, struct wl_data_device *dev, uint32_t t,
                              lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev); LNV_UNUSED(t);
    if (st->rx.dropped || st->rx.offer == NULL) return;
    st->rx.x = x;
    st->rx.y = y;
    st->rx.pending_events |= LNV_WL_DND_EV_MOTION_;
    if (st->drop_hooks.on_enter == NULL && st->rx.accept_wire_mime[0] != '\0') {
        lnv_wl_core_dnd_set_accept_(st, st->rx.offer, st->rx.enter_serial, st->rx.accept_wire_mime,
                                    LNV_WL_DND_ACTION_COPY_, LNV_WL_DND_ACTION_COPY_, false);
    }
    lnv_wl_push_wake_(st->wake_type);
}

static void lnv_wl_dd_leave_(void *data, struct wl_data_device *dev)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev);
    if (st->rx.dropped || st->rx.legacy_fetching) {
        st->rx.saw_leave_after_drop = true;
        st->rx.legacy_saw_leave = true;
        st->rx.pending_events |= LNV_WL_DND_EV_POST_DROP_LEAVE_;
        lnv_wl_push_wake_(st->wake_type);
        return;
    }
    if (st->rx.offer == NULL && !st->rx.hover_active && !st->rx.legacy_active) return;
    st->rx.pending_events |= LNV_WL_DND_EV_LEAVE_;
    lnv_wl_push_wake_(st->wake_type);
}

static void lnv_wl_dd_drop_(void *data, struct wl_data_device *dev)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev);
    if (st->rx.offer == NULL || st->rx.dropped) return;
    st->rx.dropped = true;
    st->rx.pending_events |= LNV_WL_DND_EV_DROP_;
    /* Send wl_data_offer.receive IMMEDIATELY inside hover_queue dispatch (before SDL destroys its offer). */
    if (st->rx.accept_wire_mime[0] != '\0' && !st->rx.accept_is_own_session &&
        st->rx.offer->proxy != NULL && !st->rx.offer->finished) {
        int fds[2];
        if (lnv_wl_core_make_recv_pipe_(fds)) {
            st->api.proxy_marshal((struct wl_proxy *)st->rx.offer->proxy, LNV_WL_DATA_OFFER_RECEIVE_,
                                  st->rx.accept_wire_mime, fds[1]);
            if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
            (void)close(fds[1]);
            if (st->rx.early_fd >= 0) (void)close(st->rx.early_fd);
            st->rx.early_fd = fds[0];
            memcpy(st->rx.early_wire_mime, st->rx.accept_wire_mime, sizeof(st->rx.early_wire_mime));
        }
    }
    lnv_wl_push_wake_(st->wake_type);
}

static void lnv_wl_dd_selection_(void *data, struct wl_data_device *dev, struct wl_data_offer *id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LnvWlOffer_ *o = lnv_wl_pop_pending_offer_(st, id);
    LNV_UNUSED(dev);
    if (o == NULL && id != NULL && st->sel_offer != NULL && st->sel_offer->proxy == id) {
        o = st->sel_offer;
        lnv_wl_core_offer_ref_(o);
    }
    if (o != NULL && o->proxy != NULL) {
        st->api.proxy_set_queue((struct wl_proxy *)o->proxy, NULL);
    }
    if (st->sel_offer != NULL) {
        lnv_wl_core_offer_unref_(st->sel_offer);
        st->sel_offer = NULL;
    }
    st->sel_offer = o;
}

static const LnvWlDataDeviceListener_ lnv_wl_dd_listener_ = {
    lnv_wl_dd_offer_, lnv_wl_dd_enter_, lnv_wl_dd_leave_, lnv_wl_dd_motion_,
    lnv_wl_dd_drop_, lnv_wl_dd_selection_
};

/* ==== Legacy LNV_EVENT_DROP_* emission (shared hover/read path, zero-linked from drop_in) ===== */

static LnvPlatformWindow *lnv_wl_find_window_by_surface_(LnvPlatform *p, struct wl_surface *surface)
{
    LnvPlatformWindow *w;
    if (p == NULL || surface == NULL) return NULL;
    for (w = p->windows; w != NULL; w = w->next) {
        SDL_Window *sw;
        struct wl_surface *ws;
        if (w->deferred_destroy || w->native_lost) continue;
        sw = (SDL_Window *)lnv_sdl_window_handle_(w);
        if (sw == NULL) continue;
        ws = (struct wl_surface *)SDL_GetPointerProperty(SDL_GetWindowProperties(sw),
                                                         SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
        if (ws == surface) return w;
    }
    return NULL;
}

static void lnv_wl_queue_legacy_ev_(LnvPlatform *p, LnvEventType type, uint32_t wid,
                                    float x, float y, const char *str)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.window_id = wid;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.drop.x = x;
    ev.u.drop.y = y;
    (void)lnv_platform_queue_event_(p, &ev, str != NULL ? &str : NULL, str != NULL ? 1u : 0u);
}

static int lnv_wl_hex_val_(uint8_t c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
    return -1;
}

/* Minimal RFC-2483 file:// decoder for legacy LNV_EVENT_DROP_FILE (avoids linking drop_in/uri_list). */
static void lnv_wl_legacy_emit_uri_list_(LnvPlatform *p, uint32_t wid, float x, float y,
                                         const uint8_t *raw, size_t raw_len)
{
    size_t pos = 0u;
    while (pos < raw_len) {
        size_t start = pos, end;
        while (pos < raw_len && raw[pos] != '\n') pos++;
        end = pos;
        if (pos < raw_len && raw[pos] == '\n') pos++;
        if (end > start && raw[end - 1u] == '\r') end--;
        if (end <= start || raw[start] == '#') continue;
        if (end - start < 8u || memcmp(raw + start, "file://", 7u) != 0) continue;
        start += 7u;
        if (end - start >= 10u && memcmp(raw + start, "localhost/", 10u) == 0) {
            start += 9u;
        } else if (raw[start] != '/') {
            continue; /* non-local host */
        }
        {
            size_t len = end - start, out_len = 0u, k;
            char *path = (char *)lnv_alloc(p->allocator, len + 1u, 1u);
            bool bad = false;
            if (path == NULL) continue;
            for (k = 0u; k < len; ++k) {
                if (raw[start + k] == '%' && k + 2u < len) {
                    int hi = lnv_wl_hex_val_(raw[start + k + 1u]);
                    int lo = lnv_wl_hex_val_(raw[start + k + 2u]);
                    if (hi >= 0 && lo >= 0) {
                        uint8_t b = (uint8_t)((hi << 4) | lo);
                        if (b == 0u) { bad = true; break; }
                        path[out_len++] = (char)b;
                        k += 2u;
                        continue;
                    }
                }
                if (raw[start + k] == 0u) { bad = true; break; }
                path[out_len++] = (char)raw[start + k];
            }
            path[out_len] = '\0';
            if (!bad && out_len > 0u) {
                lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_FILE, wid, x, y, path);
            }
            lnv_free(p->allocator, path, len + 1u, 1u);
        }
    }
}

/* Resolves an xdg-desktop-portal FileTransfer key via org.freedesktop.portal.Documents
 * (KI-2056) using the shared non-blocking D-Bus client (dbus_client_linux.c). */
static uint32_t lnv_wl_legacy_emit_portal_(LnvPlatform *p, uint32_t wid, float x, float y,
                                           const uint8_t *raw, size_t raw_len)
{
    const LnvDBusApi_ *api;
    char key[257];
    const char *key_ptr;
    char addr[PATH_MAX * 3u + 32u];
    LnvDBusConnection_ *conn = NULL;
    LnvDBusMessage_ *call = NULL;
    LnvDBusMessage_ *reply = NULL;
    LnvDBusMessageIter_ it, dict;
    int64_t deadline_ns;
    size_t klen = raw_len, i;
    uint32_t emitted = 0u;

    if (raw == NULL) return 0u;
    while (klen > 0u && (raw[klen - 1u] == 0u || raw[klen - 1u] == '\r' || raw[klen - 1u] == '\n')) {
        klen--;
    }
    if (klen == 0u || klen >= sizeof(key)) return 0u;
    for (i = 0u; i < klen; ++i) {
        if (raw[i] < 0x20u || raw[i] == 0x7Fu) return 0u;
    }
    memcpy(key, raw, klen);
    key[klen] = '\0';
    if (!lnv_utf8_validate(key, klen, NULL)) return 0u;

    api = lnv_dbus_client_api_();
    if (api == NULL || !lnv_dbus_client_session_addr_(addr, sizeof(addr))) return 0u;
    deadline_ns = lnv_time_now_ns() + LNV_WL_PORTAL_TIMEOUT_MS_ * LNV_NS_PER_MS;
    conn = lnv_dbus_client_connect_(api, addr, deadline_ns, NULL, NULL);
    if (conn == NULL) return 0u;

    call = api->msg_new_method_call("org.freedesktop.portal.Documents",
                                    "/org/freedesktop/portal/documents",
                                    "org.freedesktop.portal.FileTransfer",
                                    "RetrieveFiles");
    if (call == NULL) goto done;
    key_ptr = key;
    api->msg_iter_init_append(call, &it);
    if (!api->msg_iter_append_basic(&it, LNV_DBUS_TYPE_STRING_, &key_ptr)) goto done;
    if (!api->msg_iter_open_container(&it, LNV_DBUS_TYPE_ARRAY_, "{sv}", &dict)) goto done;
    if (!api->msg_iter_close_container(&it, &dict)) {
        if (api->msg_iter_abandon_container_if_open != NULL) {
            api->msg_iter_abandon_container_if_open(&it, &dict);
        }
        goto done;
    }

    reply = lnv_dbus_client_call_(api, conn, call, deadline_ns, NULL, NULL, NULL);
    if (reply != NULL && api->msg_get_type(reply) == LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_) {
        LnvDBusMessageIter_ rit, arr;
        if (api->msg_iter_init(reply, &rit) &&
            api->msg_iter_get_arg_type(&rit) == LNV_DBUS_TYPE_ARRAY_) {
            api->msg_iter_recurse(&rit, &arr);
            while (emitted < LNV_TRANSFER_MAX_FILES &&
                   api->msg_iter_get_arg_type(&arr) == LNV_DBUS_TYPE_STRING_) {
                const char *path = NULL;
                api->msg_iter_get_basic(&arr, &path);
                if (path != NULL && path[0] == '/') {
                    lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_FILE, wid, x, y, path);
                    emitted++;
                }
                if (!api->msg_iter_next(&arr)) break;
            }
        }
    }

done:
    if (call != NULL) api->msg_unref(call);
    if (reply != NULL) api->msg_unref(reply);
    api->conn_close(conn);
    api->conn_unref(conn);
    return emitted;
}

static void lnv_wl_rx_reset_legacy_(LnvWlDragState_ *st)
{
    if (st->rx.legacy_fd >= 0) {
        (void)close(st->rx.legacy_fd);
        st->rx.legacy_fd = -1;
    }
    lnv_unix_recv_free_(&st->rx.legacy_recv);
    if (st->rx.legacy_offer != NULL) {
        lnv_wl_core_offer_destroy_proxy_(st->rx.legacy_offer);
        lnv_wl_core_offer_unref_(st->rx.legacy_offer);
        st->rx.legacy_offer = NULL;
    }
    st->rx.legacy_active = false;
    st->rx.legacy_fetching = false;
    st->rx.legacy_is_portal = false;
    st->rx.legacy_is_uri_list = false;
    st->rx.legacy_saw_leave = false;
    st->rx.legacy_wid = 0u;
}

static void lnv_wl_rx_finish_legacy_(LnvPlatform *p, LnvWlDragState_ *st, LnvResult res)
{
    uint8_t *raw = NULL;
    size_t raw_len = 0u, raw_cap = 0u;
    uint32_t wid = st->rx.legacy_wid;
    float x = st->rx.legacy_x, y = st->rx.legacy_y;
    bool is_portal = st->rx.legacy_is_portal;
    bool is_uri = st->rx.legacy_is_uri_list;
    LnvUnixTypeKind_ kind = st->rx.legacy_text_kind;
    bool ok_fin = false;

    if (st->rx.legacy_fd >= 0) {
        (void)close(st->rx.legacy_fd);
        st->rx.legacy_fd = -1;
    }
    if (res == LNV_OK) {
        lnv_unix_recv_take_(&st->rx.legacy_recv, &raw, &raw_len, &raw_cap);
    } else {
        lnv_unix_recv_free_(&st->rx.legacy_recv);
    }
    if (is_portal) {
        if (res == LNV_OK && !(raw_len == 0u && st->rx.legacy_saw_leave) &&
            lnv_wl_legacy_emit_portal_(p, wid, x, y, raw, raw_len) > 0u) {
            ok_fin = true;
        } else if (st->rx.legacy_offer != NULL && st->rx.legacy_offer->proxy != NULL &&
                   !st->rx.legacy_offer->finished && !st->rx.legacy_saw_leave) {
            bool fb_portal = false, fb_uri = false;
            const LnvUnixTypeEntry_ *fb = lnv_wl_pick_legacy_mime_(&st->rx.legacy_offer->types, false,
                                                                   &fb_portal, &fb_uri);
            int fds[2];
            if (fb != NULL && lnv_wl_core_make_recv_pipe_(fds)) {
                st->api.proxy_marshal((struct wl_proxy *)st->rx.legacy_offer->proxy,
                                      LNV_WL_DATA_OFFER_RECEIVE_, fb->wire_name, fds[1]);
                if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
                (void)close(fds[1]);
                if (raw != NULL) lnv_free(p->allocator, raw, raw_cap, 1u);
                st->rx.legacy_fd = fds[0];
                st->rx.legacy_is_portal = false;
                st->rx.legacy_is_uri_list = fb_uri;
                st->rx.legacy_text_kind = fb->kind;
                st->rx.legacy_fetching = true;
                lnv_unix_recv_init_(&st->rx.legacy_recv, p->allocator, lnv_time_now_ns(),
                                    LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
                return;
            }
        }
    } else if (res == LNV_OK && !(raw_len == 0u && st->rx.legacy_saw_leave)) {
        if (is_uri) {
            if (raw != NULL && raw_len > 0u) {
                lnv_wl_legacy_emit_uri_list_(p, wid, x, y, raw, raw_len);
            }
            ok_fin = true;
        } else {
            uint8_t *clean = NULL;
            size_t clen = 0u, ccap = 0u;
            if (lnv_unix_decode_text_(p->allocator, kind, raw, raw_len, &clean, &clen, &ccap) == LNV_OK) {
                lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_TEXT, wid, x, y,
                                        (clean != NULL && clen > 0u) ? (const char *)clean : "");
                if (clean != NULL) lnv_free(p->allocator, clean, ccap, 1u);
                ok_fin = true;
            }
        }
    }
    if (raw != NULL) lnv_free(p->allocator, raw, raw_cap, 1u);
    lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_COMPLETE, wid, x, y, NULL);
    lnv_wl_core_dnd_finish_offer_(st, st->rx.legacy_offer, ok_fin);
    lnv_wl_rx_reset_legacy_(st);
}

static void lnv_wl_rx_step_legacy_fetch_(LnvPlatform *p, LnvWlDragState_ *st)
{
    int64_t now;
    uint32_t iters = 0u;
    if (!st->rx.legacy_fetching || st->rx.legacy_fd < 0) return;
    now = lnv_time_now_ns();
    while (iters < 32u) {
        uint8_t tmp[16384];
        ssize_t n = read(st->rx.legacy_fd, tmp, sizeof(tmp));
        if (n > 0) {
            LnvResult ar = lnv_unix_recv_append_(&st->rx.legacy_recv, tmp, (size_t)n, now);
            if (ar != LNV_OK) {
                lnv_wl_rx_finish_legacy_(p, st, ar);
                return;
            }
            iters++;
            continue;
        }
        if (n == 0) {
            lnv_wl_rx_finish_legacy_(p, st, LNV_OK);
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (lnv_unix_recv_expired_(&st->rx.legacy_recv, now)) {
                lnv_wl_rx_finish_legacy_(p, st, LNV_ERR_TIMEOUT);
            }
            return;
        }
        lnv_wl_rx_finish_legacy_(p, st, LNV_ERR_IO);
        return;
    }
}

/* Drains recorded Wayland DnD events on the platform thread (OUTSIDE SDL dispatch). */
static void lnv_wl_rx_pump_(LnvPlatform *p, LnvWlDragState_ *st)
{
    uint32_t evs = st->rx.pending_events;
    bool stale_leave = st->rx.stale_leave_pending;
    if (evs == 0u && !stale_leave) {
        lnv_wl_rx_step_legacy_fetch_(p, st);
        return;
    }
    st->rx.pending_events = 0u;
    st->rx.stale_leave_pending = false;

    if (st->drop_hooks.on_enter != NULL) {
        LnvWlOffer_ *offer = st->rx.offer;
        uint32_t gen = st->rx.session_gen;
        if (offer != NULL) lnv_wl_core_offer_ref_(offer);
        if (stale_leave && st->drop_hooks.on_leave != NULL) {
            st->drop_hooks.on_leave(st->drop_hooks.user, false);
        }
        if ((evs & LNV_WL_DND_EV_ENTER_) != 0u && st->drop_hooks.on_enter != NULL) {
            st->drop_hooks.on_enter(st->drop_hooks.user, st->rx.enter_serial, st->rx.surface,
                                    st->rx.x, st->rx.y, offer, gen);
        }
        if (((evs & LNV_WL_DND_EV_MOTION_) != 0u ||
             ((evs & LNV_WL_DND_EV_ACTION_) != 0u && (evs & LNV_WL_DND_EV_ENTER_) == 0u)) &&
            (evs & (LNV_WL_DND_EV_DROP_ | LNV_WL_DND_EV_LEAVE_)) == 0u &&
            st->drop_hooks.on_motion != NULL) {
            st->drop_hooks.on_motion(st->drop_hooks.user, st->rx.x, st->rx.y);
        }
        if ((evs & LNV_WL_DND_EV_POST_DROP_LEAVE_) != 0u && st->drop_hooks.on_leave != NULL) {
            st->drop_hooks.on_leave(st->drop_hooks.user, true);
        }
        if ((evs & LNV_WL_DND_EV_DROP_) != 0u) {
            int efd = st->rx.early_fd;
            char emime[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            bool saw_leave = st->rx.saw_leave_after_drop;
            memcpy(emime, st->rx.early_wire_mime, sizeof(emime));
            st->rx.early_fd = -1;
            st->rx.early_wire_mime[0] = '\0';
            if (st->rx.offer == offer) {
                lnv_wl_core_offer_unref_(st->rx.offer);
                st->rx.offer = NULL;
            }
            if (st->drop_hooks.on_drop != NULL) {
                /* A motion read together with the drop is not asked about again, but its place counts. */
                st->drop_hooks.on_drop(st->drop_hooks.user, st->rx.x, st->rx.y, efd,
                                       emime[0] != '\0' ? emime : NULL, saw_leave);
            } else if (efd >= 0) {
                (void)close(efd);
            }
        } else if ((evs & LNV_WL_DND_EV_LEAVE_) != 0u) {
            if (st->rx.offer == offer) {
                lnv_wl_core_offer_unref_(st->rx.offer);
                st->rx.offer = NULL;
            }
            if (st->drop_hooks.on_leave != NULL) {
                st->drop_hooks.on_leave(st->drop_hooks.user, false);
            } else {
                lnv_wl_core_dnd_leave_hover_(st, gen);
            }
        }
        if (offer != NULL) lnv_wl_core_offer_unref_(offer);
        return;
    }

    /* Legacy LNV_EVENT_DROP_* path (when clipboard/drag holds wl_data_device without set_drop_handler). */
    {
        uint32_t gen = st->rx.session_gen;
        if (stale_leave && st->rx.legacy_active) {
            lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_COMPLETE, st->rx.legacy_wid,
                                    st->rx.legacy_x, st->rx.legacy_y, NULL);
            st->rx.legacy_active = false;
        }
        if ((evs & LNV_WL_DND_EV_ENTER_) != 0u) {
            LnvPlatformWindow *w = lnv_wl_find_window_by_surface_(p, st->rx.surface);
            if (w != NULL && st->rx.offer != NULL && st->rx.accept_wire_mime[0] != '\0') {
                st->rx.legacy_active = true;
                st->rx.legacy_wid = w->id;
                st->rx.legacy_x = (float)((double)st->rx.x / 256.0);
                st->rx.legacy_y = (float)((double)st->rx.y / 256.0);
                lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_BEGIN, w->id, st->rx.legacy_x, st->rx.legacy_y, NULL);
                lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_POSITION, w->id, st->rx.legacy_x, st->rx.legacy_y, NULL);
            } else {
                st->rx.legacy_active = false;
            }
        }
        if ((evs & LNV_WL_DND_EV_MOTION_) != 0u && st->rx.legacy_active) {
            st->rx.legacy_x = (float)((double)st->rx.x / 256.0);
            st->rx.legacy_y = (float)((double)st->rx.y / 256.0);
            lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_POSITION, st->rx.legacy_wid,
                                    st->rx.legacy_x, st->rx.legacy_y, NULL);
        }
        if ((evs & LNV_WL_DND_EV_DROP_) != 0u) {
            int efd = st->rx.early_fd;
            LnvWlOffer_ *o = st->rx.offer;
            st->rx.early_fd = -1;
            st->rx.early_wire_mime[0] = '\0';
            st->rx.offer = NULL;
            lnv_wl_core_dnd_leave_hover_(st, gen);
            if (st->rx.legacy_active && efd >= 0 && o != NULL) {
                st->rx.legacy_offer = o;
                st->rx.legacy_fd = efd;
                st->rx.legacy_fetching = true;
                st->rx.legacy_saw_leave = st->rx.saw_leave_after_drop;
                lnv_unix_recv_init_(&st->rx.legacy_recv, p->allocator, lnv_time_now_ns(),
                                    LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
            } else {
                if (efd >= 0) (void)close(efd);
                if (st->rx.legacy_active) {
                    lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_COMPLETE, st->rx.legacy_wid,
                                            st->rx.legacy_x, st->rx.legacy_y, NULL);
                    st->rx.legacy_active = false;
                }
                if (o != NULL) {
                    lnv_wl_core_dnd_finish_offer_(st, o, false);
                    lnv_wl_core_offer_unref_(o);
                }
            }
        } else if ((evs & LNV_WL_DND_EV_LEAVE_) != 0u) {
            if (st->rx.offer != NULL) {
                lnv_wl_core_offer_unref_(st->rx.offer);
                st->rx.offer = NULL;
            }
            if (st->rx.legacy_active) {
                lnv_wl_queue_legacy_ev_(p, LNV_EVENT_DROP_COMPLETE, st->rx.legacy_wid,
                                        st->rx.legacy_x, st->rx.legacy_y, NULL);
                st->rx.legacy_active = false;
            }
            lnv_wl_core_dnd_leave_hover_(st, gen);
        }
    }
    lnv_wl_rx_step_legacy_fetch_(p, st);
}

/* ==== wl_registry listener (default queue, platform thread ONLY) ============================== */

static struct wl_proxy *lnv_wl_reg_bind_(LnvWlDragState_ *st, struct wl_registry *reg,
                                         uint32_t name, const struct wl_interface *iface,
                                         uint32_t ver)
{
    if (st->api.proxy_marshal_flags != NULL) {
        return st->api.proxy_marshal_flags((struct wl_proxy *)reg, LNV_WL_REGISTRY_BIND_,
                                           iface, ver, 0u, name, *(const char *const *)iface, ver, NULL);
    }
    return st->api.proxy_marshal_constructor_versioned((struct wl_proxy *)reg, LNV_WL_REGISTRY_BIND_,
                                                         iface, ver, name, *(const char *const *)iface, ver, NULL);
}

static void lnv_wl_reg_global_(void *data, struct wl_registry *reg, uint32_t name,
                               const char *iface, uint32_t version)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    if (iface == NULL) return;
    if (strcmp(iface, "wl_seat") == 0 && st->seat == NULL) {
        uint32_t bind_ver = version < 5u ? version : 5u;
        struct wl_proxy *p = lnv_wl_reg_bind_(st, reg, name, st->api.seat_iface, bind_ver);
        if (p != NULL) {
            st->seat = (struct wl_seat *)p;
            st->seat_name = name;
            st->seat_ver = bind_ver;
            (void)lnv_wl_add_listener_(&st->api, p, &lnv_wl_seat_listener_, st);
        }
    } else if (strcmp(iface, "wl_data_device_manager") == 0 && st->ddm == NULL) {
        uint32_t bind_ver = version < 3u ? version : 3u;
        struct wl_proxy *p = lnv_wl_reg_bind_(st, reg, name, st->api.ddm_iface, bind_ver);
        if (p != NULL) {
            st->ddm = (struct wl_data_device_manager *)p;
            st->ddm_name = name;
            st->ddm_ver = bind_ver;
        }
    } else if (strcmp(iface, "wl_compositor") == 0 && st->compositor == NULL &&
               st->api.compositor_iface != NULL && st->api.surface_iface != NULL) {
        uint32_t bind_ver = version < 4u ? version : 4u;
        struct wl_proxy *p = lnv_wl_reg_bind_(st, reg, name, st->api.compositor_iface, bind_ver);
        if (p != NULL) {
            st->compositor = (struct wl_compositor *)p;
            st->compositor_name = name;
        }
    } else if (strcmp(iface, "wl_shm") == 0 && st->shm == NULL &&
               st->api.shm_iface != NULL && st->api.shm_pool_iface != NULL &&
               st->api.buffer_iface != NULL) {
        struct wl_proxy *p = lnv_wl_reg_bind_(st, reg, name, st->api.shm_iface, 1u);
        if (p != NULL) {
            st->shm = (struct wl_shm *)p;
            st->shm_name = name;
        }
    } else if (strcmp(iface, "xdg_activation_v1") == 0 && st->activation == NULL &&
               st->api.surface_iface != NULL) {
        lnv_wl_act_activate_types_[1] = st->api.surface_iface;
        {
            struct wl_proxy *p = lnv_wl_reg_bind_(st, reg, name,
                                                  (const struct wl_interface *)(const void *)&lnv_wl_xdg_activation_iface_,
                                                  1u);
            if (p != NULL) {
                st->activation = p;
                st->activation_name = name;
            }
        }
    } else if (strcmp(iface, "wp_alpha_modifier_v1") == 0) {
        /* SDL3 binds wp_alpha_modifier_v1 itself; we track availability for honest caps/errors. */
        st->has_alpha_modifier = true;
        st->alpha_modifier_name = name;
    } else if ((strcmp(iface, "wp_color_manager_v1") == 0 ||
                strcmp(iface, "frog_color_management_factory_v1") == 0) &&
               !st->has_color_manager) {
        /* SDL3 binds color-management-v1 / frog-color-management itself and populates window HDR props. */
        st->has_color_manager = true;
        st->color_manager_name = name;
    }
}

static void lnv_wl_destroy_offers_(LnvWlDragState_ *st)
{
    while (st->pending_offers != NULL) {
        LnvWlOffer_ *cur = st->pending_offers;
        st->pending_offers = cur->next;
        cur->next = NULL;
        lnv_wl_core_offer_unref_(cur);
    }
    st->pending_offer_count = 0u;
    if (st->rx.early_fd >= 0) {
        (void)close(st->rx.early_fd);
        st->rx.early_fd = -1;
    }
    if (st->rx.offer != NULL) {
        lnv_wl_core_offer_unref_(st->rx.offer);
        st->rx.offer = NULL;
    }
    lnv_wl_rx_reset_legacy_(st);
    st->rx.hover_active = false;
    st->rx.pending_events = 0u;
    if (st->sel_offer != NULL) {
        lnv_wl_core_offer_unref_(st->sel_offer);
        st->sel_offer = NULL;
    }
}

static void lnv_wl_release_data_device_(LnvWlDragState_ *st)
{
    lnv_wl_destroy_offers_(st);
    if (st->data_device != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->data_device, LNV_WL_DATA_DEVICE_RELEASE_, 2u);
        st->data_device = NULL;
        lnv_wl_set_sdl_drops_(true);
    }
}

static void lnv_wl_reg_global_remove_(void *data, struct wl_registry *reg, uint32_t name)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(reg);
    if (st->seat != NULL && name == st->seat_name) {
        if (st->drag_active && st->drag_out_cancel_active != NULL) {
            st->drag_out_cancel_active(st);
        }
        lnv_wl_release_data_device_(st);
        if (st->pointer != NULL) {
            lnv_wl_destroy_proxy_(&st->api, st->pointer, LNV_WL_POINTER_RELEASE_, 3u);
            st->pointer = NULL;
        }
        if (st->keyboard != NULL) {
            lnv_wl_destroy_proxy_(&st->api, st->keyboard, LNV_WL_KEYBOARD_RELEASE_, 3u);
            st->keyboard = NULL;
        }
        if (st->touch != NULL) {
            lnv_wl_destroy_proxy_(&st->api, st->touch, LNV_WL_TOUCH_RELEASE_, 3u);
            st->touch = NULL;
        }
        lnv_wl_destroy_proxy_(&st->api, st->seat, LNV_WL_SEAT_RELEASE_, 5u);
        st->seat = NULL;
        st->seat_name = 0u;
        st->pointer_surface = NULL;
        st->kbd_surface = NULL;
        st->has_input_serial = false;
        st->has_serial = false;
        st->serial_surface = NULL;
        st->serial_kind = LNV_WL_SERIAL_NONE_;
    } else if (st->ddm != NULL && name == st->ddm_name) {
        if (st->drag_active && st->drag_out_cancel_active != NULL) {
            st->drag_out_cancel_active(st);
        }
        lnv_wl_release_data_device_(st);
        st->api.proxy_destroy((struct wl_proxy *)st->ddm);
        st->ddm = NULL;
        st->ddm_name = 0u;
        st->ddm_ver = 0u;
    } else if (st->compositor != NULL && name == st->compositor_name) {
        st->api.proxy_destroy((struct wl_proxy *)st->compositor);
        st->compositor = NULL;
        st->compositor_name = 0u;
    } else if (st->shm != NULL && name == st->shm_name) {
        st->api.proxy_destroy((struct wl_proxy *)st->shm);
        st->shm = NULL;
        st->shm_name = 0u;
    } else if (st->activation != NULL && name == st->activation_name) {
        lnv_wl_destroy_proxy_(&st->api, st->activation, LNV_WL_XDG_ACT_DESTROY_, 1u);
        st->activation = NULL;
        st->activation_name = 0u;
    } else if (st->has_alpha_modifier && name == st->alpha_modifier_name) {
        st->has_alpha_modifier = false;
        st->alpha_modifier_name = 0u;
    } else if (st->has_color_manager && name == st->color_manager_name) {
        st->has_color_manager = false;
        st->color_manager_name = 0u;
    }
}

static const LnvWlRegistryListener_ lnv_wl_registry_listener_ = {
    lnv_wl_reg_global_, lnv_wl_reg_global_remove_
};

/* ==== Outgoing drag wl_data_source listener (drag_queue, worker thread ONLY) ================== */

static LnvDragAction lnv_wl_action_to_lnv_(uint32_t wl_act)
{
    if ((wl_act & LNV_WL_DND_ACTION_MOVE_) != 0u) return LNV_DRAG_ACTION_MOVE;
    if ((wl_act & LNV_WL_DND_ACTION_COPY_) != 0u) return LNV_DRAG_ACTION_COPY;
    return LNV_DRAG_ACTION_NONE;
}

static void lnv_wl_ds_target_(void *data, struct wl_data_source *src, const char *mime_type)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL) {
        ctx->saw_source_event = true;
        ctx->target_accepted = (mime_type != NULL);
    }
}

static void lnv_wl_ds_send_(void *data, struct wl_data_source *src,
                            const char *mime_type, int32_t fd)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    uint8_t *bytes = NULL;
    size_t len = 0u;
    LNV_UNUSED(src);
    if (fd < 0) return;
    if (ctx == NULL || ctx->shell == NULL || mime_type == NULL) {
        (void)close((int)fd);
        return;
    }
    if (lnv_drag_shell_copy_format_malloc_(ctx->shell, mime_type, &bytes, &len)) {
        if (lnv_wl_enqueue_send_to_(ctx->owner != NULL ? &ctx->owner->drag_send_jobs : NULL,
                                    (int)fd, bytes, len) && ctx->owner != NULL) {
            lnv_wl_refresh_drag_work_flag_(ctx->owner);
        }
        return;
    }
    if (ctx->has_offer && ctx->owner != NULL && ctx->owner->lazy_mu_ok &&
        mime_type[0] != '\0' && strlen(mime_type) <= LNV_CLIPBOARD_MAX_MIME_LEN) {
        /* RFC-0040 §9: offer->provide runs ONLY on the platform thread; queue request and wake it. */
        LnvWlLazySend_ *req = (LnvWlLazySend_ *)calloc(1u, sizeof(LnvWlLazySend_));
        if (req != NULL) {
            req->fd = (int)fd;
            memcpy(req->mime, mime_type, strlen(mime_type) + 1u);
            lnv_mutex_lock(&ctx->owner->lazy_mu);
            if (ctx->owner->lazy_tail != NULL) ctx->owner->lazy_tail->next = req;
            else ctx->owner->lazy_head = req;
            ctx->owner->lazy_tail = req;
            lnv_atomic_store_u32(&ctx->owner->has_lazy_work, 1u, LNV_ORDER_RELEASE);
            lnv_mutex_unlock(&ctx->owner->lazy_mu);
            lnv_wl_push_wake_(ctx->owner->wake_type);
            lnv_wayland_wake_pipe_(ctx->owner);
            return;
        }
    }
    (void)close((int)fd);
}

static void lnv_wl_ds_cancelled_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL) {
        ctx->saw_source_event = true;
        ctx->drop_finish_deadline_ns = 0;
        lnv_wl_complete_ctx_(ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
    }
}

static uint32_t lnv_wl_drop_finish_timeout_ms_override_ = 0u;
void lnv_wl_set_drop_finish_timeout_ms_for_test_(uint32_t ms) { lnv_wl_drop_finish_timeout_ms_override_ = ms; }

static int64_t lnv_wl_drop_finish_timeout_ns_(void)
{
    uint32_t ms = lnv_wl_drop_finish_timeout_ms_override_;
    return (int64_t)(ms > 0u ? ms : LNV_WL_DROP_FINISH_TIMEOUT_MS_) * LNV_NS_PER_MS;
}

static void lnv_wl_ds_drop_performed_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL) {
        ctx->saw_source_event = true;
        lnv_atomic_store_u32(&ctx->drop_performed, 1u, LNV_ORDER_RELEASE);
        ctx->drop_finish_deadline_ns = lnv_time_now_ns() + lnv_wl_drop_finish_timeout_ns_();
        if (ctx->has_offer && ctx->owner != NULL) {
            lnv_atomic_store_u32(&ctx->owner->lazy_make_files_pending, 1u, LNV_ORDER_RELEASE);
            lnv_atomic_store_u32(&ctx->owner->has_lazy_work, 1u, LNV_ORDER_RELEASE);
            lnv_wl_push_wake_(ctx->owner->wake_type);
            lnv_wayland_wake_pipe_(ctx->owner);
        }
    }
}

static void lnv_wl_ds_finished_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LnvDragAction act;
    LNV_UNUSED(src);
    if (ctx == NULL || ctx->shell == NULL) return;
    ctx->saw_source_event = true;
    ctx->drop_finish_deadline_ns = 0;
    act = ctx->negotiated_action;
    if (act == LNV_DRAG_ACTION_NONE) {
        act = lnv_drag_xdnd_choose_action_(lnv_drag_shell_allowed_actions_(ctx->shell),
                                           LNV_DRAG_ACTION_COPY);
        if (act == LNV_DRAG_ACTION_LINK) act = LNV_DRAG_ACTION_COPY;
    }
    lnv_wl_complete_ctx_(ctx, act, LNV_OK, true);
}

static void lnv_wl_ds_action_(void *data, struct wl_data_source *src, uint32_t dnd_action)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL) {
        ctx->saw_source_event = true;
        ctx->negotiated_action = lnv_wl_action_to_lnv_(dnd_action);
    }
}

static const LnvWlDataSourceListener_ lnv_wl_ds_listener_ = {
    lnv_wl_ds_target_, lnv_wl_ds_send_, lnv_wl_ds_cancelled_,
    lnv_wl_ds_drop_performed_, lnv_wl_ds_finished_, lnv_wl_ds_action_
};

/* ==== Drag icon creation (attach/scale/damage/commit AFTER start_drag) ======================= */

static int lnv_wl_create_shm_fd_(size_t size)
{
    int fd;
    char tmpl[] = "/tmp/lnv-dnd-XXXXXX";
#if defined(MFD_CLOEXEC)
    fd = memfd_create("lnv-dnd-icon", MFD_CLOEXEC);
    if (fd >= 0) {
        if (ftruncate(fd, (off_t)size) == 0) return fd;
        (void)close(fd);
    }
#endif
    fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    (void)unlink(tmpl);
    if (ftruncate(fd, (off_t)size) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

typedef struct LnvWlIconInfo_ {
    struct wl_surface *surface;
    struct wl_buffer *buffer;
    int32_t buf_scale;
    int32_t logical_w;
    int32_t logical_h;
    int32_t hx_dip;
    int32_t hy_dip;
} LnvWlIconInfo_;

static bool lnv_wl_prepare_icon_surface_(LnvWlDragState_ *st, LnvDragShell_ *shell,
                                         float src_scale, LnvWlIconInfo_ *out_info)
{
    uint32_t pw = 0u, ph = 0u;
    int32_t hx = 0, hy = 0;
    uint8_t *rgba = NULL;
    size_t bytes = 0u, stride = 0u, i, px_count;
    int fd;
    uint8_t *map;
    struct wl_shm_pool *pool;
    struct wl_buffer *buf;
    struct wl_surface *surf;
    uint32_t comp_ver, shm_ver;
    int32_t buf_scale, logical_w, logical_h;

    memset(out_info, 0, sizeof(*out_info));
    if (st->compositor == NULL || st->shm == NULL) return false;
    if (!lnv_drag_shell_copy_preview_malloc_(shell, &pw, &ph, &hx, &hy, &rgba, &bytes)) return false;
    if (pw == 0u || ph == 0u || rgba == NULL || lnv_mul_overflow_size((size_t)pw, 4u, &stride)) {
        free(rgba);
        return false;
    }
    px_count = (size_t)pw * (size_t)ph;
    if (bytes < px_count * 4u) {
        free(rgba);
        return false;
    }
    fd = lnv_wl_create_shm_fd_(bytes);
    if (fd < 0) {
        free(rgba);
        return false;
    }
    map = (uint8_t *)mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        (void)close(fd);
        free(rgba);
        return false;
    }
    for (i = 0u; i < px_count; ++i) {
        uint32_t r = (uint32_t)rgba[i * 4u + 0u];
        uint32_t g = (uint32_t)rgba[i * 4u + 1u];
        uint32_t b = (uint32_t)rgba[i * 4u + 2u];
        uint32_t a = (uint32_t)rgba[i * 4u + 3u];
        map[i * 4u + 0u] = (uint8_t)((b * a + 127u) / 255u);
        map[i * 4u + 1u] = (uint8_t)((g * a + 127u) / 255u);
        map[i * 4u + 2u] = (uint8_t)((r * a + 127u) / 255u);
        map[i * 4u + 3u] = (uint8_t)a;
    }
    (void)munmap(map, bytes);
    free(rgba);

    shm_ver = st->api.proxy_get_version((struct wl_proxy *)st->shm);
    pool = (struct wl_shm_pool *)((st->api.proxy_marshal_flags != NULL)
                                      ? st->api.proxy_marshal_flags((struct wl_proxy *)st->shm,
                                                                    LNV_WL_SHM_CREATE_POOL_,
                                                                    st->api.shm_pool_iface, shm_ver, 0u,
                                                                    NULL, fd, (int32_t)bytes)
                                      : st->api.proxy_marshal_constructor_versioned(
                                            (struct wl_proxy *)st->shm, LNV_WL_SHM_CREATE_POOL_,
                                            st->api.shm_pool_iface, shm_ver, NULL, fd, (int32_t)bytes));
    (void)close(fd);
    if (pool == NULL) return false;
    buf = (struct wl_buffer *)((st->api.proxy_marshal_flags != NULL)
                                   ? st->api.proxy_marshal_flags((struct wl_proxy *)pool,
                                                                 LNV_WL_SHM_POOL_CREATE_BUFFER_,
                                                                 st->api.buffer_iface, shm_ver, 0u,
                                                                 NULL, 0, (int32_t)pw, (int32_t)ph,
                                                                 (int32_t)stride, LNV_WL_SHM_FORMAT_ARGB8888_)
                                   : st->api.proxy_marshal_constructor_versioned(
                                         (struct wl_proxy *)pool, LNV_WL_SHM_POOL_CREATE_BUFFER_,
                                         st->api.buffer_iface, shm_ver, NULL, 0, (int32_t)pw,
                                         (int32_t)ph, (int32_t)stride, LNV_WL_SHM_FORMAT_ARGB8888_));
    lnv_wl_destroy_proxy_(&st->api, pool, LNV_WL_SHM_POOL_DESTROY_, 1u);
    if (buf == NULL) return false;

    comp_ver = st->api.proxy_get_version((struct wl_proxy *)st->compositor);
    surf = (struct wl_surface *)((st->api.proxy_marshal_flags != NULL)
                                     ? st->api.proxy_marshal_flags((struct wl_proxy *)st->compositor,
                                                                   LNV_WL_COMPOSITOR_CREATE_SURFACE_,
                                                                   st->api.surface_iface, comp_ver, 0u, NULL)
                                     : st->api.proxy_marshal_constructor_versioned(
                                           (struct wl_proxy *)st->compositor,
                                           LNV_WL_COMPOSITOR_CREATE_SURFACE_,
                                           st->api.surface_iface, comp_ver, NULL));
    if (surf == NULL) {
        lnv_wl_destroy_proxy_(&st->api, buf, LNV_WL_BUFFER_DESTROY_, 1u);
        return false;
    }

    buf_scale = (src_scale > 0.0f) ? (int32_t)floorf(src_scale + 0.5f) : 1;
    if (buf_scale < 1) buf_scale = 1;
    if (comp_ver < 3u) buf_scale = 1;
    logical_w = (int32_t)(pw / (uint32_t)buf_scale);
    logical_h = (int32_t)(ph / (uint32_t)buf_scale);
    if (logical_w < 1) logical_w = 1;
    if (logical_h < 1) logical_h = 1;
    if (hx < 0) hx = 0;
    if (hx >= logical_w) hx = logical_w - 1;
    if (hy < 0) hy = 0;
    if (hy >= logical_h) hy = logical_h - 1;

    out_info->surface = surf;
    out_info->buffer = buf;
    out_info->buf_scale = buf_scale;
    out_info->logical_w = logical_w;
    out_info->logical_h = logical_h;
    out_info->hx_dip = hx;
    out_info->hy_dip = hy;
    return true;
}

static void lnv_wl_commit_icon_surface_(LnvWlDragState_ *st, const LnvWlIconInfo_ *info)
{
    uint32_t comp_ver;
    if (info == NULL || info->surface == NULL || info->buffer == NULL) return;
    comp_ver = st->api.proxy_get_version((struct wl_proxy *)info->surface);
    if (comp_ver >= 3u && info->buf_scale > 1) {
        st->api.proxy_marshal((struct wl_proxy *)info->surface,
                              LNV_WL_SURFACE_SET_BUFFER_SCALE_, info->buf_scale);
    }
    st->api.proxy_marshal((struct wl_proxy *)info->surface, LNV_WL_SURFACE_ATTACH_,
                          info->buffer, -info->hx_dip, -info->hy_dip);
    st->api.proxy_marshal((struct wl_proxy *)info->surface, LNV_WL_SURFACE_DAMAGE_,
                          0, 0, info->logical_w, info->logical_h);
    st->api.proxy_marshal((struct wl_proxy *)info->surface, LNV_WL_SURFACE_COMMIT_);
}

/* ==== Outgoing-drag worker thread (drag_queue + drag_send_jobs ONLY) ========================== */

static void lnv_wl_wake_worker_(LnvWlDragState_ *st)
{
    if (st != NULL && st->drag_wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t wr = write(st->drag_wake_pipe[1], &b, 1u);
        LNV_UNUSED(wr);
    }
}

/* Adopt lazy provide() payloads completed on the platform thread into the worker's drag_send_jobs
 * so large transfers stream at 2 ms cadence unaffected by UI rendering and slide the drop deadline. */
static void lnv_wl_adopt_ready_sends_(LnvWlDragState_ *st)
{
    LnvWlSendJob_ *ready = NULL;
    bool adopted = false;
    if (st == NULL || !st->lazy_mu_ok) return;
    lnv_mutex_lock(&st->lazy_mu);
    ready = st->lazy_ready_head;
    st->lazy_ready_head = NULL;
    st->lazy_ready_tail = NULL;
    lnv_mutex_unlock(&st->lazy_mu);

    while (ready != NULL) {
        LnvWlSendJob_ *job = ready;
        ready = job->next;
        (void)lnv_wl_enqueue_send_to_(&st->drag_send_jobs, job->fd, job->bytes, job->len);
        free(job);
        adopted = true;
    }
    if (adopted && st->active_src_ctx != NULL && st->active_src_ctx->drop_finish_deadline_ns > 0) {
        st->active_src_ctx->drop_finish_deadline_ns = lnv_time_now_ns() + lnv_wl_drop_finish_timeout_ns_();
    }
    if (adopted) {
        lnv_mutex_lock(&st->lazy_mu);
        if (st->lazy_providing == 0u && st->lazy_head == NULL && st->lazy_ready_head == NULL &&
            lnv_atomic_load_u32(&st->lazy_make_files_pending, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_atomic_store_u32(&st->has_lazy_work, 0u, LNV_ORDER_RELEASE);
        }
        lnv_mutex_unlock(&st->lazy_mu);
    }
}

static void lnv_wl_worker_fn_(void *user)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)user;
    while (lnv_atomic_load_u32(&st->worker_stop, LNV_ORDER_ACQUIRE) == 0u) {
        bool drained = false;
        lnv_wl_adopt_ready_sends_(st);
        while (st->api.display_dispatch_queue_pending(st->dpy, st->drag_queue) > 0) {
            drained = true;
        }
        if (!drained && st->api.display_prepare_read_queue != NULL &&
            st->api.display_read_events != NULL &&
            st->api.display_cancel_read != NULL &&
            st->dpy_fd >= 0) {
            if (st->api.display_prepare_read_queue(st->dpy, st->drag_queue) == 0) {
                struct pollfd pfds[2];
                nfds_t nfds = 1u;
                int timeout_ms = st->drag_send_jobs != NULL ? 2 : LNV_WL_WORKER_POLL_MS_;
                (void)st->api.display_flush(st->dpy);
                pfds[0].fd = st->dpy_fd;
                pfds[0].events = POLLIN;
                pfds[0].revents = 0;
                if (st->drag_wake_pipe[0] >= 0) {
                    pfds[1].fd = st->drag_wake_pipe[0];
                    pfds[1].events = POLLIN;
                    pfds[1].revents = 0;
                    nfds = 2u;
                }
                if (poll(pfds, nfds, timeout_ms) > 0 && (pfds[0].revents & POLLIN) != 0) {
                    (void)st->api.display_read_events(st->dpy);
                } else {
                    st->api.display_cancel_read(st->dpy);
                }
                if (nfds == 2u && (pfds[1].revents & POLLIN) != 0) {
                    char scratch[32];
                    while (read(st->drag_wake_pipe[0], scratch, sizeof(scratch)) > 0) {
                    }
                }
                while (st->api.display_dispatch_queue_pending(st->dpy, st->drag_queue) > 0) {
                }
            }
        } else if (!drained) {
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
        lnv_wl_adopt_ready_sends_(st);
        if (lnv_wl_step_send_list_(&st->drag_send_jobs) &&
            st->active_src_ctx != NULL && st->active_src_ctx->drop_finish_deadline_ns > 0) {
            st->active_src_ctx->drop_finish_deadline_ns = lnv_time_now_ns() + lnv_wl_drop_finish_timeout_ns_();
        }
        if (st->active_src_ctx != NULL &&
            st->active_src_ctx->drop_finish_deadline_ns > 0 &&
            lnv_time_now_ns() >= st->active_src_ctx->drop_finish_deadline_ns &&
            st->drag_send_jobs == NULL &&
            lnv_atomic_load_u32(&st->has_lazy_work, LNV_ORDER_ACQUIRE) == 0u) {
            st->active_src_ctx->drop_finish_deadline_ns = 0;
            lnv_wl_complete_ctx_(st->active_src_ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
        }
        lnv_wl_refresh_drag_work_flag_(st);
    }
}

static void lnv_wl_start_worker_(LnvWlDragState_ *st)
{
    if (st->worker_running) return;
    lnv_atomic_store_u32(&st->worker_stop, 0u, LNV_ORDER_RELAXED);
    if (lnv_thread_create(NULL, lnv_wl_worker_fn_, st, "lnv_wl_dnd", &st->worker) == LNV_OK) {
        st->worker_running = true;
    }
}

static void lnv_wl_stop_worker_(LnvWlDragState_ *st)
{
    if (!st->worker_running) return;
    lnv_atomic_store_u32(&st->worker_stop, 1u, LNV_ORDER_RELEASE);
    if (st->drag_wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t wr = write(st->drag_wake_pipe[1], &b, 1u);
        LNV_UNUSED(wr);
    }
    lnv_thread_join(st->worker);
    st->worker = NULL;
    st->worker_running = false;
}

static void lnv_wl_free_lazy_sends_(LnvWlDragState_ *st)
{
    LnvWlLazySend_ *cur = NULL;
    LnvWlSendJob_ *ready = NULL;
    if (st->lazy_mu_ok) {
        lnv_mutex_lock(&st->lazy_mu);
        cur = st->lazy_head;
        st->lazy_head = NULL;
        st->lazy_tail = NULL;
        ready = st->lazy_ready_head;
        st->lazy_ready_head = NULL;
        st->lazy_ready_tail = NULL;
        lnv_atomic_store_u32(&st->lazy_make_files_pending, 0u, LNV_ORDER_RELEASE);
        lnv_atomic_store_u32(&st->has_lazy_work, 0u, LNV_ORDER_RELEASE);
        lnv_mutex_unlock(&st->lazy_mu);
    }
    while (cur != NULL) {
        LnvWlLazySend_ *next = cur->next;
        if (cur->fd >= 0) (void)close(cur->fd);
        free(cur);
        cur = next;
    }
    while (ready != NULL) {
        LnvWlSendJob_ *next = ready->next;
        if (ready->fd >= 0) (void)close(ready->fd);
        free(ready->bytes);
        free(ready);
        ready = next;
    }
}

static void lnv_wl_clear_active_(LnvWlDragState_ *st)
{
    st->drag_active = false;
    st->offer_gave_files = false;
    st->own_drop = false;
    lnv_wl_free_lazy_sends_(st);
    if (st->active_source != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->active_source, LNV_WL_DATA_SOURCE_DESTROY_, 1u);
        st->active_source = NULL;
    }
    if (st->icon_surface != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->icon_surface, LNV_WL_SURFACE_DESTROY_, 1u);
        st->icon_surface = NULL;
    }
    if (st->icon_buffer != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->icon_buffer, LNV_WL_BUFFER_DESTROY_, 1u);
        st->icon_buffer = NULL;
    }
    if (st->active_src_ctx != NULL) {
        if (st->active_src_ctx->shell != NULL) {
            lnv_drag_shell_unbind_(st->active_src_ctx->shell);
            lnv_drag_shell_release_(st->active_src_ctx->shell);
            st->active_src_ctx->shell = NULL;
        }
        free(st->active_src_ctx);
        st->active_src_ctx = NULL;
    }
    if (st->keep_dd_mask == 0u && !st->rx.legacy_fetching) {
        lnv_wl_release_data_device_(st);
    }
    st->drag_saw_leave = false;
    st->unacked_release_deadline_ns = 0;
    lnv_wl_refresh_drag_work_flag_(st);
}

static void lnv_wl_move_globals_to_default_(LnvWlDragState_ *st)
{
    if (st->registry != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->registry, NULL);
    if (st->seat != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->seat, NULL);
    if (st->pointer != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->pointer, NULL);
    if (st->keyboard != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->keyboard, NULL);
    if (st->touch != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->touch, NULL);
    if (st->ddm != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->ddm, NULL);
    if (st->compositor != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->compositor, NULL);
    if (st->shm != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->shm, NULL);
    if (st->activation != NULL) st->api.proxy_set_queue((struct wl_proxy *)st->activation, NULL);
}

void *lnv_wayland_drag_init_(LnvPlatform *p, uint32_t wake_type)
{
    struct wl_display *dpy;
    void *lib;
    LnvWlDragState_ *st;
    struct wl_event_queue *init_q = NULL;
    void *dpy_wrapper = NULL;

    if (p == NULL) return NULL;
    dpy = (struct wl_display *)SDL_GetPointerProperty(SDL_GetGlobalProperties(),
                                                      SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER,
                                                      NULL);
    if (dpy == NULL) return NULL;
    lib = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (lib == NULL) return NULL;

    st = (LnvWlDragState_ *)lnv_alloc(p->allocator, sizeof(LnvWlDragState_),
                                      LNV_ALIGNOF(LnvWlDragState_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    st->lib = lib;
    st->dpy = dpy;
    st->dpy_fd = -1;
    st->wake_type = wake_type;
    st->drag_wake_pipe[0] = -1;
    st->drag_wake_pipe[1] = -1;
    st->hover_wake_pipe[0] = -1;
    st->hover_wake_pipe[1] = -1;
    st->rx.early_fd = -1;
    st->rx.legacy_fd = -1;

    if (!lnv_wl_load_api_(lib, &st->api)) goto fail;
    if (st->api.display_get_fd != NULL) st->dpy_fd = st->api.display_get_fd(dpy);
    if (pipe2(st->hover_wake_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        st->hover_wake_pipe[0] = st->hover_wake_pipe[1] = -1;
    }

    st->sel_queue = st->api.display_create_queue(dpy);
    st->hover_queue = st->api.display_create_queue(dpy);
    init_q = st->api.display_create_queue(dpy);
    if (st->sel_queue == NULL || st->hover_queue == NULL || init_q == NULL) goto fail;

    dpy_wrapper = st->api.proxy_create_wrapper(dpy);
    if (dpy_wrapper == NULL) goto fail;
    st->api.proxy_set_queue((struct wl_proxy *)dpy_wrapper, init_q);
    st->registry = (struct wl_registry *)((st->api.proxy_marshal_flags != NULL)
                                              ? st->api.proxy_marshal_flags(
                                                    (struct wl_proxy *)dpy_wrapper,
                                                    LNV_WL_DISPLAY_GET_REGISTRY_,
                                                    st->api.registry_iface, 1u, 0u, NULL)
                                              : st->api.proxy_marshal_constructor_versioned(
                                                    (struct wl_proxy *)dpy_wrapper,
                                                    LNV_WL_DISPLAY_GET_REGISTRY_,
                                                    st->api.registry_iface, 1u, NULL));
    if (st->registry == NULL) goto fail;
    (void)lnv_wl_add_listener_(&st->api, (struct wl_proxy *)st->registry, &lnv_wl_registry_listener_, st);
    (void)st->api.display_roundtrip_queue(dpy, init_q);
    if (st->seat != NULL) {
        (void)st->api.display_roundtrip_queue(dpy, init_q);
    }

    /* Move all persistent globals & input proxies to the default queue (NULL) so SDL dispatches them
     * when waking from SDL_WaitEventTimeout, with zero extra threads and zero extra idle wakeups. */
    lnv_wl_move_globals_to_default_(st);
    while (st->api.display_dispatch_queue_pending(dpy, init_q) > 0) {
    }
    lnv_wl_move_globals_to_default_(st);
    st->api.proxy_wrapper_destroy(dpy_wrapper);
    st->api.event_queue_destroy(init_q);
    return st;

fail:
    if (dpy_wrapper != NULL) st->api.proxy_wrapper_destroy(dpy_wrapper);
    if (init_q != NULL) st->api.event_queue_destroy(init_q);
    lnv_wayland_drag_destroy_(p, st);
    return NULL;
}

void lnv_wayland_drag_destroy_(LnvPlatform *p, void *state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    if (st == NULL) return;
    st->keep_dd_mask = 0u;
    memset(&st->drop_hooks, 0, sizeof(st->drop_hooks));
    if (st->drag_out_destroy != NULL) st->drag_out_destroy(st);
    lnv_wl_free_send_list_(&st->clip_send_jobs);
    lnv_wl_release_data_device_(st);
    if (st->pointer != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->pointer, LNV_WL_POINTER_RELEASE_, 3u);
        st->pointer = NULL;
    }
    if (st->keyboard != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->keyboard, LNV_WL_KEYBOARD_RELEASE_, 3u);
        st->keyboard = NULL;
    }
    if (st->touch != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->touch, LNV_WL_TOUCH_RELEASE_, 3u);
        st->touch = NULL;
    }
    if (st->seat != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->seat, LNV_WL_SEAT_RELEASE_, 5u);
        st->seat = NULL;
    }
    if (st->ddm != NULL) {
        st->api.proxy_destroy((struct wl_proxy *)st->ddm);
        st->ddm = NULL;
    }
    if (st->compositor != NULL) {
        st->api.proxy_destroy((struct wl_proxy *)st->compositor);
        st->compositor = NULL;
    }
    if (st->shm != NULL) {
        st->api.proxy_destroy((struct wl_proxy *)st->shm);
        st->shm = NULL;
    }
    if (st->activation != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->activation, LNV_WL_XDG_ACT_DESTROY_, 1u);
        st->activation = NULL;
    }
    if (st->registry != NULL) {
        st->api.proxy_destroy((struct wl_proxy *)st->registry);
        st->registry = NULL;
    }
    if (st->hover_queue != NULL) {
        st->api.event_queue_destroy(st->hover_queue);
        st->hover_queue = NULL;
    }
    if (st->sel_queue != NULL) {
        st->api.event_queue_destroy(st->sel_queue);
        st->sel_queue = NULL;
    }
    if (st->hover_wake_pipe[0] >= 0) { (void)close(st->hover_wake_pipe[0]); st->hover_wake_pipe[0] = -1; }
    if (st->hover_wake_pipe[1] >= 0) { (void)close(st->hover_wake_pipe[1]); st->hover_wake_pipe[1] = -1; }
    /* Intentionally keep libwayland-client.so.0 loaded to avoid dlclose TLS/atexit crashes. */
    lnv_free(p->allocator, st, sizeof(LnvWlDragState_), LNV_ALIGNOF(LnvWlDragState_));
}

bool lnv_wayland_drag_supported_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    return st != NULL && st->seat != NULL && st->ddm != NULL && st->ddm_ver >= 3u;
}

bool lnv_wayland_drag_has_pending_work_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    if (st == NULL) return false;
    if (st->rx.hover_active || st->rx.legacy_fetching || st->rx.pending_events != 0u ||
        st->clip_send_jobs != NULL || st->extra_pending > 0 || st->drag_active) {
        return true;
    }
    return lnv_atomic_load_u32(&st->has_drag_work, LNV_ORDER_ACQUIRE) != 0u ||
           lnv_atomic_load_u32(&st->has_lazy_work, LNV_ORDER_ACQUIRE) != 0u;
}

bool lnv_wayland_is_hovering_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    return st != NULL && st->rx.hover_active && st->hover_queue != NULL;
}

void lnv_wayland_wake_pipe_(void *state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    if (st != NULL && st->hover_wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t wr = write(st->hover_wake_pipe[1], &b, 1u);
        LNV_UNUSED(wr);
    }
}

void lnv_wayland_drain_wake_pipe_(void *state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    if (st != NULL && st->hover_wake_pipe[0] >= 0) {
        char scratch[32];
        while (read(st->hover_wake_pipe[0], scratch, sizeof(scratch)) > 0) {
        }
    }
}

/* Hover-queue wait/poll used by lnv_sdl_pump while a drag hovers our window: reads the Wayland
 * socket and dispatches hover_queue STRICTLY BEFORE SDL_PollEvent runs on the default queue. */
void lnv_wayland_hover_pump_(LnvPlatform *p, void *state, int32_t wait_ms)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    if (st == NULL || st->dpy == NULL || st->hover_queue == NULL || !st->rx.hover_active) return;

    if (st->api.display_prepare_read_queue == NULL ||
        st->api.display_read_events == NULL ||
        st->api.display_cancel_read == NULL ||
        st->dpy_fd < 0) {
        while (st->api.display_dispatch_queue_pending(st->dpy, st->hover_queue) > 0) {
        }
        return;
    }

    while (st->api.display_prepare_read_queue(st->dpy, st->hover_queue) != 0) {
        if (st->api.display_dispatch_queue_pending(st->dpy, st->hover_queue) <= 0) return;
        if (!st->rx.hover_active || st->rx.pending_events != 0u) return;
    }

    (void)st->api.display_flush(st->dpy);
    {
        struct pollfd pfds[2];
        nfds_t nfds = 1u;
        int prc;
        pfds[0].fd = st->dpy_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        if (st->hover_wake_pipe[0] >= 0) {
            pfds[1].fd = st->hover_wake_pipe[0];
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2u;
        }
        prc = poll(pfds, nfds, wait_ms > 20 ? 20 : (wait_ms < 0 ? 0 : wait_ms));
        if (prc > 0 && (pfds[0].revents & POLLIN) != 0) {
            (void)st->api.display_read_events(st->dpy);
        } else {
            st->api.display_cancel_read(st->dpy);
        }
        if (prc > 0 && nfds == 2u && (pfds[1].revents & POLLIN) != 0) {
            lnv_wayland_drain_wake_pipe_(st);
            if (p != NULL) p->woken = true;
        }
    }
    while (st->api.display_dispatch_queue_pending(st->dpy, st->hover_queue) > 0) {
    }
}

static __attribute__((noinline)) void lnv_wl_drain_lazy_sends_(LnvPlatform *p, LnvWlDragState_ *st)
{
    LnvWlLazySend_ *list = NULL;
    bool drop_now;
    bool is_dropped;
    LnvDragPayload_ *pl = NULL;
    uint64_t active_id = 0ull;

    if (st == NULL || p == NULL || !st->lazy_mu_ok) return;
    lnv_mutex_lock(&st->lazy_mu);
    list = st->lazy_head;
    st->lazy_head = NULL;
    st->lazy_tail = NULL;
    drop_now = (lnv_atomic_exchange_u32(&st->lazy_make_files_pending, 0u, LNV_ORDER_ACQ_REL) != 0u);
    if (list == NULL && !drop_now) {
        lnv_mutex_unlock(&st->lazy_mu);
        return;
    }
    /* Hold lazy_providing across the detached batch so the worker thread adopting an earlier
     * payload cannot clear has_lazy_work while a later provide() is still running. */
    st->lazy_providing++;
    lnv_atomic_store_u32(&st->has_lazy_work, 1u, LNV_ORDER_RELEASE);
    lnv_mutex_unlock(&st->lazy_mu);

    if (drop_now && st->rx.hover_active && st->hover_queue != NULL) {
        /* Re-dispatch hover_queue after taking drop_now: if wl_data_device.leave arrived together
         * with wl_data_source.dnd_drop_performed after our earlier rx_pump, clear hover_active
         * before checking own_target so an external drop still runs make_files. */
        lnv_wayland_hover_pump_(p, st, 0);
        lnv_wl_rx_pump_(p, st);
    }

    is_dropped = drop_now ||
                 (st->active_src_ctx != NULL &&
                  lnv_atomic_load_u32(&st->active_src_ctx->drop_performed, LNV_ORDER_ACQUIRE) != 0u);
    if (st->active_src_ctx != NULL && st->active_src_ctx->shell != NULL) {
        active_id = lnv_drag_shell_drag_id_(st->active_src_ctx->shell);
        if (p->active_drag_id == active_id) pl = p->active_drag_payload;
    }

    {
        /* Count an active hover on one of our own windows (enter without leave) as our own drop
         * even if the worker thread saw dnd_drop_performed before hover_queue dispatched drop. */
        bool own_target = st->own_drop ||
                          (st->drag_active && st->rx.hover_active &&
                           (st->rx.pending_events & LNV_WL_DND_EV_LEAVE_) == 0u);
        if (drop_now && !own_target && st->offer_gave_files &&
            pl != NULL && pl->offer != NULL && pl->offer_ops != NULL && pl->offer_ops->make_files != NULL) {
            LnvResult mr = pl->offer_ops->make_files(p, pl);
            if (mr != LNV_OK && st->active_src_ctx != NULL) {
                lnv_wl_complete_ctx_(st->active_src_ctx, LNV_DRAG_ACTION_NONE, mr, false);
            }
            pl = (p->active_drag_id == active_id) ? p->active_drag_payload : NULL;
        }

        while (list != NULL) {
            LnvWlLazySend_ *req = list;
            uint8_t *bytes = NULL;
            size_t len = 0u;
            bool is_files = false;
            list = req->next;
            if (pl != NULL && pl->offer != NULL && pl->offer_ops != NULL &&
                pl->offer_ops->provide_malloc != NULL) {
                bool dropped_ext = is_dropped && !(own_target && pl->session != NULL);
                if (pl->offer_ops->provide_malloc(p, pl, req->mime, dropped_ext, &bytes, &len, &is_files)) {
                    if (is_files) st->offer_gave_files = true;
                    if (len > 0u && bytes != NULL) {
                        LnvWlSendJob_ *job = (LnvWlSendJob_ *)calloc(1u, sizeof(LnvWlSendJob_));
                        if (job != NULL) {
                            job->fd = req->fd;
                            job->bytes = bytes;
                            job->len = len;
                            req->fd = -1;
                            lnv_mutex_lock(&st->lazy_mu);
                            if (st->lazy_ready_tail != NULL) st->lazy_ready_tail->next = job;
                            else st->lazy_ready_head = job;
                            st->lazy_ready_tail = job;
                            lnv_atomic_store_u32(&st->has_lazy_work, 1u, LNV_ORDER_RELEASE);
                            lnv_mutex_unlock(&st->lazy_mu);
                            lnv_wl_wake_worker_(st);
                        } else {
                            free(bytes);
                        }
                    } else {
                        free(bytes);
                    }
                }
                pl = (p->active_drag_id == active_id) ? p->active_drag_payload : NULL;
            }
            if (req->fd >= 0) (void)close(req->fd);
            free(req);
        }
    }

    lnv_mutex_lock(&st->lazy_mu);
    if (st->lazy_providing > 0u) st->lazy_providing--;
    if (st->lazy_providing == 0u && st->lazy_head == NULL && st->lazy_ready_head == NULL &&
        lnv_atomic_load_u32(&st->lazy_make_files_pending, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_atomic_store_u32(&st->has_lazy_work, 0u, LNV_ORDER_RELEASE);
    }
    lnv_mutex_unlock(&st->lazy_mu);
}

static void lnv_wl_drag_out_cancel_active_(LnvWlDragState_ *st)
{
    if (st != NULL && st->active_src_ctx != NULL) {
        lnv_wl_complete_ctx_(st->active_src_ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
    }
}

static void lnv_wl_drag_out_destroy_(LnvWlDragState_ *st)
{
    lnv_wl_stop_worker_(st);
    lnv_wl_free_send_list_(&st->drag_send_jobs);
    lnv_wl_clear_active_(st);
    if (st->drag_queue != NULL) {
        st->api.event_queue_destroy(st->drag_queue);
        st->drag_queue = NULL;
    }
    if (st->drag_wake_pipe[0] >= 0) { (void)close(st->drag_wake_pipe[0]); st->drag_wake_pipe[0] = -1; }
    if (st->drag_wake_pipe[1] >= 0) { (void)close(st->drag_wake_pipe[1]); st->drag_wake_pipe[1] = -1; }
    if (st->lazy_mu_ok) {
        lnv_mutex_destroy(&st->lazy_mu);
        st->lazy_mu_ok = false;
    }
}

static void lnv_wl_drag_out_pump_(LnvPlatform *p, LnvWlDragState_ *st)
{
    uint64_t drag_id = 0ull;
    LnvDragAction action = LNV_DRAG_ACTION_NONE;
    LnvResult res = LNV_OK;
    bool accepted = false;

    lnv_wl_drain_lazy_sends_(p, st);

    if (st->drag_active && st->active_src_ctx != NULL &&
        st->unacked_release_deadline_ns > 0 &&
        lnv_time_now_ns() >= st->unacked_release_deadline_ns) {
        st->unacked_release_deadline_ns = 0;
        lnv_wl_complete_ctx_(st->active_src_ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
    }

    if (st->active_src_ctx != NULL && st->active_src_ctx->shell != NULL &&
        lnv_drag_shell_take_pending_complete_(st->active_src_ctx->shell,
                                              &drag_id, &action, &res, &accepted)) {
        bool dropped;
        bool own_drop;
        bool own_moves;
        lnv_wl_stop_worker_(st);
        lnv_wl_drain_lazy_sends_(p, st);
        dropped = (lnv_atomic_load_u32(&st->active_src_ctx->drop_performed, LNV_ORDER_ACQUIRE) != 0u) ||
                  st->own_drop || accepted;
        own_drop = st->own_drop;
        own_moves = p->own_drag_moves;
        p->own_drag_moves = false;
        lnv_wl_clear_active_(st);
        if (st->drag_send_jobs != NULL) {
            lnv_wl_start_worker_(st);
        }
        lnv_platform_drag_finish_ex_(p, drag_id, action, res, accepted,
                                     dropped, dropped && !own_drop, NAN, NAN, own_moves);
    } else if (st->worker_running && st->active_src_ctx == NULL &&
               lnv_atomic_load_u32(&st->has_drag_work, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_wl_stop_worker_(st);
    } else if (!st->drag_active && st->keep_dd_mask == 0u &&
               !st->rx.legacy_fetching && !st->rx.hover_active && st->data_device != NULL) {
        lnv_wl_release_data_device_(st);
    }
}

void lnv_wayland_drag_pump_(LnvPlatform *p, void *state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    if (st == NULL) return;

    (void)lnv_wl_step_send_list_(&st->clip_send_jobs);
    lnv_wl_rx_pump_(p, st);
    if (st->drag_out_pump != NULL) {
        st->drag_out_pump(p, st);
    } else if (st->keep_dd_mask == 0u && !st->rx.legacy_fetching &&
               !st->rx.hover_active && st->data_device != NULL) {
        lnv_wl_release_data_device_(st);
    }
}

LnvResult lnv_wayland_start_drag_(LnvPlatform *p, void *state, LnvPlatformWindow *src, uint64_t drag_id,
                                  LnvDragPayload_ *payload, bool *out_is_sync)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    SDL_Window *sdlWin;
    struct wl_surface *origin;
    LnvDragShell_ *shell;
    LnvWlSourceCtx_ *ctx;
    struct wl_data_source *ds;
    LnvWlIconInfo_ icon_info;
    char *mimeList = NULL;
    uint32_t mimeCount = 0u;
    size_t off = 0u;
    uint32_t i;
    uint32_t wl_actions = 0u;

    if (out_is_sync != NULL) *out_is_sync = false;
    if (st == NULL || st->dpy == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_start_drag: Wayland client library unavailable");
    }
    if (!st->lazy_mu_ok) {
        if (lnv_mutex_init(&st->lazy_mu) != LNV_OK) {
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
        }
        st->lazy_mu_ok = true;
    }
    if (st->drag_wake_pipe[0] < 0) {
        if (pipe2(st->drag_wake_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
            st->drag_wake_pipe[0] = st->drag_wake_pipe[1] = -1;
        }
    }
    if (st->drag_queue == NULL) {
        st->drag_queue = st->api.display_create_queue(st->dpy);
        if (st->drag_queue == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
        }
    }
    st->drag_out_pump = lnv_wl_drag_out_pump_;
    st->drag_out_destroy = lnv_wl_drag_out_destroy_;
    st->drag_out_cancel_active = lnv_wl_drag_out_cancel_active_;
    lnv_wl_core_dispatch_default_nb_(st);
    if (st->seat == NULL || st->ddm == NULL || st->ddm_ver < 3u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_start_drag: compositor lacks wl_seat or wl_data_device_manager v3+");
    }
    if (src == NULL || payload == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_start_drag: invalid source window");
    }
    sdlWin = (SDL_Window *)lnv_sdl_window_handle_(src);
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: SDL window handle unavailable");
    }
    origin = (struct wl_surface *)SDL_GetPointerProperty(SDL_GetWindowProperties(sdlWin),
                                                         SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER,
                                                         NULL);
    if (origin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: Wayland wl_surface unavailable");
    }
    if (!st->has_serial || st->serial_surface != origin) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_start_drag: no active pointer/touch press serial on source surface");
    }

    shell = lnv_drag_shell_create_(drag_id, payload, st->wake_type);
    if (shell == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
    }
    ctx = (LnvWlSourceCtx_ *)calloc(1u, sizeof(LnvWlSourceCtx_));
    if (ctx == NULL) {
        lnv_drag_shell_unbind_(shell);
        lnv_drag_shell_release_(shell);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
    }
    ctx->owner = st;
    ctx->shell = shell;
    ctx->ddm_version = st->ddm_ver;
    ctx->has_offer = (payload->offer != NULL);

    ds = lnv_wl_core_create_source_(st);
    if (ds == NULL) {
        free(ctx);
        lnv_drag_shell_unbind_(shell);
        lnv_drag_shell_release_(shell);
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: wl_data_source creation failed");
    }
    /* Assign outgoing drag source EXCLUSIVELY to drag_queue (pumped by worker thread). */
    st->api.proxy_set_queue((struct wl_proxy *)ds, st->drag_queue);
    (void)lnv_wl_add_listener_(&st->api, (struct wl_proxy *)ds, &lnv_wl_ds_listener_, ctx);

    if (lnv_drag_shell_copy_mime_list_malloc_(shell, &mimeList, &mimeCount) && mimeList != NULL) {
        for (i = 0u; i < mimeCount; ++i) {
            const char *m = mimeList + off;
            off += strlen(m) + 1u;
            st->api.proxy_marshal((struct wl_proxy *)ds, LNV_WL_DATA_SOURCE_OFFER_, m);
        }
        free(mimeList);
    }

    {
        LnvDragAction allowed = lnv_drag_shell_allowed_actions_(shell);
        if ((allowed & LNV_DRAG_ACTION_COPY) != 0u) wl_actions |= LNV_WL_DND_ACTION_COPY_;
        if ((allowed & LNV_DRAG_ACTION_MOVE) != 0u) wl_actions |= LNV_WL_DND_ACTION_MOVE_;
        if (wl_actions == 0u) wl_actions = LNV_WL_DND_ACTION_COPY_;
        st->api.proxy_marshal((struct wl_proxy *)ds, LNV_WL_DATA_SOURCE_SET_ACTIONS_, wl_actions);
    }

    memset(&icon_info, 0, sizeof(icon_info));
    (void)lnv_wl_prepare_icon_surface_(st, shell, src->scale, &icon_info);

    if (lnv_wl_core_ensure_dd_(st) == NULL) {
        lnv_wl_destroy_proxy_(&st->api, ds, LNV_WL_DATA_SOURCE_DESTROY_, 1u);
        if (icon_info.surface != NULL) lnv_wl_destroy_proxy_(&st->api, icon_info.surface, LNV_WL_SURFACE_DESTROY_, 1u);
        if (icon_info.buffer != NULL) lnv_wl_destroy_proxy_(&st->api, icon_info.buffer, LNV_WL_BUFFER_DESTROY_, 1u);
        free(ctx);
        lnv_drag_shell_unbind_(shell);
        lnv_drag_shell_release_(shell);
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: wl_data_device creation failed");
    }

    /* The worker stops only here: a failure above must not strand what the previous drag still sends. */
    lnv_wl_stop_worker_(st);
    st->active_source = ds;
    st->active_src_ctx = ctx;
    st->icon_surface = icon_info.surface;
    st->icon_buffer = icon_info.buffer;
    st->drag_active = true;
    st->drag_saw_leave = false;
    st->offer_gave_files = false;
    st->own_drop = false;
    st->unacked_release_deadline_ns = 0;
    lnv_wl_refresh_drag_work_flag_(st);
    lnv_wl_start_worker_(st);
    if (!st->worker_running) { /* nobody would answer the target or notice the end */
        lnv_wl_free_send_list_(&st->drag_send_jobs);
        lnv_wl_clear_active_(st);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: no thread for the drag");
    }

    st->api.proxy_marshal((struct wl_proxy *)st->data_device, LNV_WL_DATA_DEVICE_START_DRAG_,
                          ds, origin, st->icon_surface, st->serial_value);
    if (icon_info.surface != NULL) {
        lnv_wl_commit_icon_surface_(st, &icon_info);
    }
    st->has_serial = false;
    st->serial_surface = NULL;
    st->serial_kind = LNV_WL_SERIAL_NONE_;
    (void)st->api.display_flush(st->dpy);
    lnv_platform_drag_emit_cancel_(p, src);
    return LNV_OK;
}

LnvResult lnv_wayland_cancel_drag_(LnvPlatform *p, void *state, uint64_t drag_id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    if (st == NULL || st->active_src_ctx == NULL || st->active_src_ctx->shell == NULL ||
        lnv_drag_shell_drag_id_(st->active_src_ctx->shell) != drag_id) {
        return LNV_ERR_NOT_FOUND;
    }
    lnv_drag_shell_request_cancel_(st->active_src_ctx->shell);
    lnv_wl_stop_worker_(st);
    p->own_drag_moves = false;
    lnv_wl_clear_active_(st);
    if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
    if (st->drag_send_jobs != NULL) lnv_wl_start_worker_(st);
    lnv_platform_drag_finish_ex_(p, drag_id, LNV_DRAG_ACTION_NONE, LNV_OK, false,
                                 false, false, NAN, NAN, false);
    return LNV_OK;
}

void lnv_wayland_cleanup_drag_(LnvPlatform *p, void *state, uint64_t drag_id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    LNV_UNUSED(p); LNV_UNUSED(drag_id);
    if (st == NULL) return;
    lnv_wl_stop_worker_(st);
    lnv_wl_clear_active_(st);
    if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
}

/* ==== Shared Wayland core exports (clipboard_wayland.c, clipboard_offer_wayland.c, drop_in_wayland.c) ==== */

bool lnv_wl_is_wayland_driver_(void)
{
    const char *drv = SDL_GetCurrentVideoDriver();
    return drv != NULL && strcmp(drv, "wayland") == 0;
}

const LnvWlApi_ *lnv_wl_core_api_(const LnvWlDragState_ *st)
{
    return (st != NULL) ? &st->api : NULL;
}

struct wl_display *lnv_wl_core_display_(const LnvWlDragState_ *st)
{
    return (st != NULL) ? st->dpy : NULL;
}

struct wl_event_queue *lnv_wl_core_sel_queue_(const LnvWlDragState_ *st)
{
    return (st != NULL) ? st->sel_queue : NULL;
}

struct wl_data_device_manager *lnv_wl_core_ddm_(const LnvWlDragState_ *st, uint32_t *out_ver)
{
    if (out_ver != NULL) *out_ver = (st != NULL) ? st->ddm_ver : 0u;
    return (st != NULL) ? st->ddm : NULL;
}

struct wl_data_device *lnv_wl_core_ensure_dd_(LnvWlDragState_ *st)
{
    struct wl_proxy *ddp;
    if (st == NULL || st->seat == NULL || st->ddm == NULL || st->sel_queue == NULL) return NULL;
    if (st->data_device != NULL) return st->data_device;
    ddp = (st->api.proxy_marshal_flags != NULL)
              ? st->api.proxy_marshal_flags((struct wl_proxy *)st->ddm,
                                            LNV_WL_DATA_DEVICE_MGR_GET_DEVICE_,
                                            st->api.dd_iface, st->ddm_ver, 0u, NULL, st->seat)
              : st->api.proxy_marshal_constructor_versioned(
                    (struct wl_proxy *)st->ddm, LNV_WL_DATA_DEVICE_MGR_GET_DEVICE_,
                    st->api.dd_iface, st->ddm_ver, NULL, st->seat);
    if (ddp == NULL) return NULL;
    st->data_device = (struct wl_data_device *)ddp;
    /* Roundtrip on sel_queue to collect the initial selection offer, then move to default queue. */
    st->api.proxy_set_queue(ddp, st->sel_queue);
    (void)lnv_wl_add_listener_(&st->api, ddp, &lnv_wl_dd_listener_, st);
    lnv_wl_set_sdl_drops_(false);
    (void)st->api.display_roundtrip_queue(st->dpy, st->sel_queue);
    if (!st->rx.hover_active && st->data_device != NULL) {
        st->api.proxy_set_queue((struct wl_proxy *)st->data_device, NULL);
    }
    lnv_wl_move_offers_to_default_(st, !st->rx.hover_active);
    while (st->api.display_dispatch_queue_pending(st->dpy, st->sel_queue) > 0) {
    }
    lnv_wl_move_offers_to_default_(st, !st->rx.hover_active);
    return st->data_device;
}

bool lnv_wl_core_has_seat_and_ddm_(const LnvWlDragState_ *st)
{
    return st != NULL && st->seat != NULL && st->ddm != NULL;
}

bool lnv_wl_core_has_focus_serial_(const LnvWlDragState_ *st, uint32_t *out_serial)
{
    if (st == NULL || st->kbd_surface == NULL || !st->has_input_serial) return false;
    if (out_serial != NULL) *out_serial = st->last_input_serial;
    return true;
}

bool lnv_wl_core_is_own_drag_active_(const LnvWlDragState_ *st)
{
    return st != NULL && st->drag_active;
}

void lnv_wl_core_note_own_drop_(LnvWlDragState_ *st)
{
    if (st != NULL) st->own_drop = true;
}

LnvKeyMods lnv_wl_core_mods_(const LnvWlDragState_ *st)
{
    return (st != NULL) ? st->kbd_mods : 0u;
}

LnvWlOffer_ *lnv_wl_core_sel_offer_(const LnvWlDragState_ *st)
{
    return (st != NULL) ? st->sel_offer : NULL;
}

void lnv_wl_core_forget_sel_offer_(LnvWlDragState_ *st)
{
    if (st == NULL || st->sel_offer == NULL) return;
    lnv_wl_core_offer_unref_(st->sel_offer);
    st->sel_offer = NULL;
}

void lnv_wl_core_set_drop_hooks_(LnvWlDragState_ *st, const LnvWlDropHooks_ *hooks)
{
    if (st == NULL) return;
    if (hooks != NULL) st->drop_hooks = *hooks;
    else memset(&st->drop_hooks, 0, sizeof(st->drop_hooks));
}

void lnv_wl_core_set_keep_dd_(LnvWlDragState_ *st, uint32_t bit, bool on)
{
    if (st == NULL) return;
    if (on) {
        st->keep_dd_mask |= bit;
    } else {
        st->keep_dd_mask &= ~bit;
        if (st->keep_dd_mask == 0u && !st->drag_active && !st->rx.legacy_fetching && st->data_device != NULL) {
            lnv_wl_release_data_device_(st);
        }
    }
}

void lnv_wl_core_dispatch_default_nb_(LnvWlDragState_ *st)
{
    if (st == NULL || st->dpy == NULL) return;
    /* Ours before SDL's, also for what another thread has read: SDL drops its offer on `drop`. */
    if (st->rx.hover_active && st->hover_queue != NULL) {
        while (st->api.display_dispatch_queue_pending(st->dpy, st->hover_queue) > 0) {
        }
    }
    while (st->api.display_dispatch_pending(st->dpy) > 0) {
    }
    if (st->api.display_prepare_read != NULL &&
        st->api.display_read_events != NULL &&
        st->api.display_cancel_read != NULL &&
        st->dpy_fd >= 0) {
        if (st->api.display_prepare_read(st->dpy) == 0) {
            struct pollfd pfd;
            (void)st->api.display_flush(st->dpy);
            pfd.fd = st->dpy_fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (poll(&pfd, 1u, 0) > 0 && (pfd.revents & POLLIN) != 0) {
                (void)st->api.display_read_events(st->dpy);
            } else {
                st->api.display_cancel_read(st->dpy);
            }
            /* Preserve hover_queue > default queue ordering if a drag is hovering our window. */
            if (st->rx.hover_active && st->hover_queue != NULL) {
                while (st->api.display_dispatch_queue_pending(st->dpy, st->hover_queue) > 0) {
                }
            }
            while (st->api.display_dispatch_pending(st->dpy) > 0) {
            }
        }
    }
}

bool lnv_wl_core_roundtrip_sel_(LnvWlDragState_ *st, struct wl_proxy *move_to_default)
{
    int rc;
    if (st == NULL || st->dpy == NULL || st->sel_queue == NULL) return false;
    rc = st->api.display_roundtrip_queue(st->dpy, st->sel_queue);
    if (move_to_default != NULL) {
        st->api.proxy_set_queue(move_to_default, NULL);
    }
    while (st->api.display_dispatch_queue_pending(st->dpy, st->sel_queue) > 0) {
    }
    return rc >= 0 && (st->api.display_get_error == NULL || st->api.display_get_error(st->dpy) == 0);
}

int lnv_wl_core_add_listener_(const LnvWlApi_ *api, struct wl_proxy *proxy, const void *listener, void *data)
{
    return lnv_wl_add_listener_(api, proxy, listener, data);
}

void lnv_wl_core_destroy_proxy_(const LnvWlApi_ *api, void *proxy, uint32_t destroy_opcode, uint32_t min_ver)
{
    lnv_wl_destroy_proxy_(api, proxy, destroy_opcode, min_ver);
}

void lnv_wl_core_push_wake_(const LnvWlDragState_ *st)
{
    if (st != NULL) lnv_wl_push_wake_(st->wake_type);
}

void lnv_wl_core_enqueue_clip_send_(LnvWlDragState_ *st, int fd, uint8_t *malloc_bytes, size_t len)
{
    if (lnv_wl_enqueue_send_to_(st != NULL ? &st->clip_send_jobs : NULL, fd, malloc_bytes, len) &&
        st != NULL) {
        /* Wake SDL_WaitEventTimeout(-1) so lnv_sdl_pump switches to 20 ms short wait. */
        lnv_wl_push_wake_(st->wake_type);
    }
}

bool lnv_wl_core_has_clip_sends_(const LnvWlDragState_ *st)
{
    return st != NULL && st->clip_send_jobs != NULL;
}

struct wl_data_source *lnv_wl_core_create_source_(LnvWlDragState_ *st)
{
    if (st == NULL || st->ddm == NULL) return NULL;
    return (struct wl_data_source *)((st->api.proxy_marshal_flags != NULL)
                                         ? st->api.proxy_marshal_flags(
                                               (struct wl_proxy *)st->ddm,
                                               LNV_WL_DATA_DEVICE_MGR_CREATE_SOURCE_,
                                               st->api.ds_iface, st->ddm_ver, 0u, NULL)
                                         : st->api.proxy_marshal_constructor_versioned(
                                               (struct wl_proxy *)st->ddm,
                                               LNV_WL_DATA_DEVICE_MGR_CREATE_SOURCE_,
                                               st->api.ds_iface, st->ddm_ver, NULL));
}

void lnv_wl_core_adjust_pending_(LnvWlDragState_ *st, int32_t delta)
{
    if (st == NULL) return;
    st->extra_pending += delta;
    if (st->extra_pending < 0) st->extra_pending = 0;
}

bool lnv_wl_core_make_recv_pipe_(int fds[2])
{
    int fl;
    /* Set O_NONBLOCK ONLY on our read end fds[0]: Wayland peers expect fds[1] to be blocking
     * so payloads larger than the 64 KiB kernel pipe buffer do not fail with EAGAIN. */
    if (pipe2(fds, O_CLOEXEC) != 0) return false;
    fl = fcntl(fds[0], F_GETFL, 0);
    if (fl < 0 || fcntl(fds[0], F_SETFL, fl | O_NONBLOCK) != 0) {
        (void)close(fds[0]);
        (void)close(fds[1]);
        return false;
    }
    return true;
}

LnvResult lnv_wl_window_raise_(LnvPlatform *p, void *state, LnvPlatformWindow *w, const char *activation_token)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    SDL_Window *sdlWin = (w != NULL) ? (SDL_Window *)lnv_sdl_window_handle_(w) : NULL;
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_window_raise: dead window");
    }
    if (activation_token != NULL && activation_token[0] != '\0') {
        struct wl_surface *surf;
        const char *env = getenv("XDG_ACTIVATION_TOKEN");
        if (env != NULL && strcmp(env, activation_token) == 0) {
            (void)unsetenv("XDG_ACTIVATION_TOKEN");
        }
        if (st == NULL || st->activation == NULL || st->dpy == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                      "lnv_platform_window_raise: Wayland compositor does not advertise xdg_activation_v1");
        }
        surf = (struct wl_surface *)SDL_GetPointerProperty(SDL_GetWindowProperties(sdlWin),
                                                           SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER,
                                                           NULL);
        if (surf == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_window_raise: Wayland wl_surface unavailable");
        }
        /* Do NOT call SDL_RaiseWindow after activating with a real token: SDL's Wayland_RaiseWindow
         * mints a weaker unfocused self-token that would downgrade the launcher/forwarded activation. */
        st->api.proxy_marshal((struct wl_proxy *)st->activation, LNV_WL_XDG_ACT_ACTIVATE_,
                              activation_token, surf);
        (void)st->api.display_flush(st->dpy);
        return LNV_OK;
    }
    if (!SDL_RaiseWindow(sdlWin)) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_window_raise: SDL_RaiseWindow failed");
    }
    return LNV_OK;
}

bool lnv_wl_has_compositor_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    return st != NULL && st->dpy != NULL && st->compositor != NULL && st->api.region_iface != NULL;
}

bool lnv_wl_has_alpha_modifier_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    return st != NULL && st->has_alpha_modifier;
}

bool lnv_wl_has_color_manager_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    return st != NULL && st->has_color_manager;
}

LnvResult lnv_wl_window_set_click_through_(LnvPlatform *p, void *state, LnvPlatformWindow *w, bool enabled)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    SDL_Window *sdlWin = (w != NULL) ? (SDL_Window *)lnv_sdl_window_handle_(w) : NULL;
    struct wl_surface *surf;

    if (!lnv_wl_has_compositor_(st)) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_click_through: Wayland compositor unavailable");
    }
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_window_set_click_through: dead window");
    }
    surf = (struct wl_surface *)SDL_GetPointerProperty(SDL_GetWindowProperties(sdlWin),
                                                       SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER,
                                                       NULL);
    if (surf == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_window_set_click_through: Wayland wl_surface unavailable");
    }
    if (enabled) {
        struct wl_proxy *reg = (st->api.proxy_marshal_flags != NULL)
                                   ? st->api.proxy_marshal_flags((struct wl_proxy *)st->compositor,
                                                                 LNV_WL_COMPOSITOR_CREATE_REGION_,
                                                                 st->api.region_iface, 1u, 0u, NULL)
                                   : st->api.proxy_marshal_constructor_versioned((struct wl_proxy *)st->compositor,
                                                                                 LNV_WL_COMPOSITOR_CREATE_REGION_,
                                                                                 st->api.region_iface, 1u, NULL);
        if (reg == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                      "lnv_platform_window_set_click_through: wl_compositor.create_region failed");
        }
        st->api.proxy_marshal((struct wl_proxy *)surf, LNV_WL_SURFACE_SET_INPUT_REGION_, reg);
        st->api.proxy_marshal((struct wl_proxy *)surf, LNV_WL_SURFACE_COMMIT_);
        lnv_wl_destroy_proxy_(&st->api, reg, LNV_WL_REGION_DESTROY_, 1u);
    } else {
        st->api.proxy_marshal((struct wl_proxy *)surf, LNV_WL_SURFACE_SET_INPUT_REGION_, (void *)NULL);
        st->api.proxy_marshal((struct wl_proxy *)surf, LNV_WL_SURFACE_COMMIT_);
    }
    (void)st->api.display_flush(st->dpy);
    return LNV_OK;
}

void lnv_wl_window_commit_(void *state, LnvPlatformWindow *w)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    SDL_Window *sdlWin = (w != NULL) ? (SDL_Window *)lnv_sdl_window_handle_(w) : NULL;
    struct wl_surface *surf;
    if (st == NULL || st->dpy == NULL || sdlWin == NULL) return;
    surf = (struct wl_surface *)SDL_GetPointerProperty(SDL_GetWindowProperties(sdlWin),
                                                       SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER,
                                                       NULL);
    if (surf == NULL) return;
    st->api.proxy_marshal((struct wl_proxy *)surf, LNV_WL_SURFACE_COMMIT_);
    (void)st->api.display_flush(st->dpy);
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
