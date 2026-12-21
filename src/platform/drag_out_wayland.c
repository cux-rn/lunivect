/*
 * Lunivect Platform - Linux Wayland wl_data_device.start_drag outgoing DnD (RFC-0026 §4.2).
 * SPDX-License-Identifier: MIT
 *
 * Loads libwayland-client.so.0 dynamically at runtime with zero hard link dependency and zero
 * Wayland header dependency (safe in C17 and C++17 unity/amalgamated builds). Attaches a
 * private wl_event_queue via wl_proxy_create_wrapper(wl_display) so SDL's default queue and
 * event loop are never disturbed. Tracks real compositor wl_pointer.button / wl_touch.down
 * press serials and NEVER fabricates a serial.
 *
 * While a drag or async send() pipe write is active, a dedicated queue worker thread pumps the
 * private wl_event_queue via wl_display_prepare_read_queue / read_events so:
 *   1. idle SDL_WaitEventTimeout(-1) wakes promptly on dnd_finished / cancelled / timeout;
 *   2. same-process drops (where SDL blocks inside read_pipe on the main thread) receive data;
 *   3. large (up to 64 MiB) send() writes proceed asynchronously via O_NONBLOCK without stalling.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "platform_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* Minimal stable Wayland core protocol ABI constants (frozen in libwayland-client). */
#define LNV_WL_MARSHAL_FLAG_DESTROY_            1u

#define LNV_WL_DISPLAY_SYNC_                    0u
#define LNV_WL_DISPLAY_GET_REGISTRY_            1u
#define LNV_WL_REGISTRY_BIND_                   0u
#define LNV_WL_COMPOSITOR_CREATE_SURFACE_       0u
#define LNV_WL_SHM_CREATE_POOL_                 0u
#define LNV_WL_SHM_POOL_CREATE_BUFFER_          0u
#define LNV_WL_SHM_POOL_DESTROY_                1u
#define LNV_WL_BUFFER_DESTROY_                  0u
#define LNV_WL_SURFACE_DESTROY_                 0u
#define LNV_WL_SURFACE_ATTACH_                  1u
#define LNV_WL_SURFACE_DAMAGE_                  2u
#define LNV_WL_SURFACE_COMMIT_                  6u
#define LNV_WL_SURFACE_SET_BUFFER_SCALE_        8u
#define LNV_WL_DATA_OFFER_ACCEPT_               0u
#define LNV_WL_DATA_OFFER_DESTROY_              2u
#define LNV_WL_DATA_OFFER_FINISH_               3u
#define LNV_WL_DATA_OFFER_SET_ACTIONS_          4u
#define LNV_WL_DATA_SOURCE_OFFER_               0u
#define LNV_WL_DATA_SOURCE_DESTROY_             1u
#define LNV_WL_DATA_SOURCE_SET_ACTIONS_         2u
#define LNV_WL_DATA_DEVICE_START_DRAG_          0u
#define LNV_WL_DATA_DEVICE_RELEASE_             2u
#define LNV_WL_DATA_DEVICE_MGR_CREATE_SOURCE_   0u
#define LNV_WL_DATA_DEVICE_MGR_GET_DEVICE_      1u
#define LNV_WL_SEAT_GET_POINTER_                0u
#define LNV_WL_SEAT_GET_TOUCH_                  2u
#define LNV_WL_SEAT_RELEASE_                    3u
#define LNV_WL_POINTER_RELEASE_                 1u
#define LNV_WL_TOUCH_RELEASE_                   0u

#define LNV_WL_SEAT_CAP_POINTER_                1u
#define LNV_WL_SEAT_CAP_TOUCH_                  4u
#define LNV_WL_POINTER_BTN_PRESSED_             1u
#define LNV_WL_SHM_FORMAT_ARGB8888_             0u

#define LNV_WL_DND_ACTION_NONE_                 0u
#define LNV_WL_DND_ACTION_COPY_                 1u
#define LNV_WL_DND_ACTION_MOVE_                 2u

#define LNV_WL_UNACKED_RELEASE_MS_              150LL
#define LNV_WL_DROP_FINISH_TIMEOUT_MS_          5000LL
#define LNV_WL_SEND_IDLE_TIMEOUT_MS_            5000LL
#define LNV_WL_WORKER_POLL_MS_                  10

struct wl_proxy;
struct wl_display;
struct wl_event_queue;
struct wl_interface;
struct wl_registry;
struct wl_seat;
struct wl_pointer;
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

typedef int32_t lnv_wl_fixed_t_;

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

typedef struct LnvWlApi_ {
    struct wl_event_queue *(*display_create_queue)(struct wl_display *dpy);
    void (*event_queue_destroy)(struct wl_event_queue *q);
    int (*display_roundtrip_queue)(struct wl_display *dpy, struct wl_event_queue *q);
    int (*display_dispatch_queue_pending)(struct wl_display *dpy, struct wl_event_queue *q);
    int (*display_flush)(struct wl_display *dpy);
    int (*display_get_fd)(struct wl_display *dpy);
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
    const struct wl_interface *touch_iface;
    const struct wl_interface *ddm_iface;
    const struct wl_interface *dd_iface;
    const struct wl_interface *ds_iface;
    const struct wl_interface *compositor_iface;
    const struct wl_interface *surface_iface;
    const struct wl_interface *shm_iface;
    const struct wl_interface *shm_pool_iface;
    const struct wl_interface *buffer_iface;
} LnvWlApi_;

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

typedef struct LnvWlSelfWin_ {
    struct wl_surface *surface;
    uint32_t window_id;
} LnvWlSelfWin_;

typedef struct LnvWlSelfDropEv_ {
    LnvEventType type;
    uint32_t window_id;
    float x;
    float y;
    char *text;
    struct LnvWlSelfDropEv_ *next;
} LnvWlSelfDropEv_;

typedef struct LnvWlDragState_ LnvWlDragState_;

typedef struct LnvWlSourceCtx_ {
    LnvWlDragState_ *owner;
    LnvDragShell_ *shell;
    uint32_t ddm_version;
    bool target_accepted;
    bool drop_performed;
    bool saw_source_event;
    int64_t drop_finish_deadline_ns;
    LnvDragAction negotiated_action;
} LnvWlSourceCtx_;

struct LnvWlDragState_ {
    void *lib;
    LnvWlApi_ api;
    struct wl_display *dpy;
    int dpy_fd;
    void *dpy_wrapper;
    struct wl_event_queue *queue;
    uint32_t wake_type;
    struct wl_registry *registry;
    struct wl_seat *seat;
    uint32_t seat_name;
    uint32_t seat_ver;
    struct wl_pointer *pointer;
    struct wl_touch *touch;
    struct wl_data_device_manager *ddm;
    uint32_t ddm_name;
    uint32_t ddm_ver;
    struct wl_data_device *data_device;
    struct wl_compositor *compositor;
    uint32_t compositor_name;
    struct wl_shm *shm;
    uint32_t shm_name;
    /* Offers tracked so focused DnD offers are NOT destroyed during enter (wlroots safety). */
    struct wl_data_offer *pending_offer;
    struct wl_data_offer *dnd_offer;
    struct wl_data_offer *sel_offer;
    /* Self-drop tracking while our lazy wl_data_device is active (fixes Weston routing to the
     * newest wl_data_device on the seat and avoids SDL's 14 ms main-thread read_pipe deadlock). */
    LnvWlSelfWin_ *self_wins;
    uint32_t self_win_count;
    bool self_has_files;
    bool self_has_text;
    uint32_t self_wl_actions;
    uint32_t dnd_target_wid;
    uint32_t dnd_enter_serial;
    float dnd_x;
    float dnd_y;
    LnvMutex self_ev_mu;
    bool self_ev_mu_ok;
    LnvWlSelfDropEv_ *self_ev_head;
    LnvWlSelfDropEv_ *self_ev_tail;
    /* Real input press serial tracking (NEVER fabricated). */
    struct wl_surface *pointer_surface;
    uint32_t pointer_buttons;
    uint32_t touch_count;
    LnvWlSerialKind_ serial_kind;
    bool has_serial;
    uint32_t serial_value;
    struct wl_surface *serial_surface;
    bool drag_saw_leave;
    int64_t unacked_release_deadline_ns;
    /* Active drag session state (owned by worker while worker_running is true). */
    struct wl_data_source *active_source;
    LnvWlSourceCtx_ *active_src_ctx;
    struct wl_surface *icon_surface;
    struct wl_buffer *icon_buffer;
    /* Async non-blocking send() pipe jobs (independent malloc buffers). */
    LnvWlSendJob_ *send_jobs;
    LnvAtomicU32 has_pending_work;
    /* Queue worker thread (active only while drag or async send_jobs are alive). */
    LnvThread *worker;
    bool worker_running;
    LnvAtomicU32 worker_stop;
    int wake_pipe[2];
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
    void *opt_flags, *opt_fd, *opt_prep, *opt_read, *opt_cancel;
    bool ok = lnv_wl_load_sym_(lib, "wl_display_create_queue", &api->display_create_queue) &&
              lnv_wl_load_sym_(lib, "wl_event_queue_destroy", &api->event_queue_destroy) &&
              lnv_wl_load_sym_(lib, "wl_display_roundtrip_queue", &api->display_roundtrip_queue) &&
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
    api->touch_iface = (const struct wl_interface *)dlsym(lib, "wl_touch_interface");
    api->ddm_iface = (const struct wl_interface *)dlsym(lib, "wl_data_device_manager_interface");
    api->dd_iface = (const struct wl_interface *)dlsym(lib, "wl_data_device_interface");
    api->ds_iface = (const struct wl_interface *)dlsym(lib, "wl_data_source_interface");
    api->compositor_iface = (const struct wl_interface *)dlsym(lib, "wl_compositor_interface");
    api->surface_iface = (const struct wl_interface *)dlsym(lib, "wl_surface_interface");
    api->shm_iface = (const struct wl_interface *)dlsym(lib, "wl_shm_interface");
    api->shm_pool_iface = (const struct wl_interface *)dlsym(lib, "wl_shm_pool_interface");
    api->buffer_iface = (const struct wl_interface *)dlsym(lib, "wl_buffer_interface");
    opt_flags = dlsym(lib, "wl_proxy_marshal_flags");
    if (opt_flags != NULL) memcpy(&api->proxy_marshal_flags, &opt_flags, sizeof(opt_flags));
    opt_fd = dlsym(lib, "wl_display_get_fd");
    if (opt_fd != NULL) memcpy(&api->display_get_fd, &opt_fd, sizeof(opt_fd));
    opt_prep = dlsym(lib, "wl_display_prepare_read_queue");
    if (opt_prep != NULL) memcpy(&api->display_prepare_read_queue, &opt_prep, sizeof(opt_prep));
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
    /* libwayland never mutates the listener table; copy pointer bits to avoid -Wcast-qual. */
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
    ctx->drop_finish_deadline_ns = 0;
    if (ctx->owner != NULL) ctx->owner->unacked_release_deadline_ns = 0;
    if (lnv_drag_shell_set_pending_complete_(ctx->shell, action, res, accepted, &wake_type)) {
        lnv_wl_push_wake_(wake_type);
    }
}

static void lnv_wl_refresh_pending_flag_(LnvWlDragState_ *st)
{
    bool busy = (st->active_src_ctx != NULL || st->send_jobs != NULL);
    lnv_atomic_store_u32(&st->has_pending_work, busy ? 1u : 0u, LNV_ORDER_RELEASE);
}

/* ==== Async non-blocking send() pipe engine =================================================== */

/* Returns: 1 = complete, 0 = would block (EAGAIN), -1 = fatal error (EPIPE / I/O). */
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

static void lnv_wl_step_send_jobs_(LnvWlDragState_ *st)
{
    LnvWlSendJob_ **pp = &st->send_jobs;
    int64_t now = lnv_time_now_ns();
    while (*pp != NULL) {
        LnvWlSendJob_ *job = *pp;
        size_t before = job->off;
        int wr = lnv_wl_write_chunk_nonblock_(job->fd, job->bytes, job->len, &job->off);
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
    lnv_wl_refresh_pending_flag_(st);
}

static void lnv_wl_free_all_send_jobs_(LnvWlDragState_ *st)
{
    LnvWlSendJob_ *cur = st->send_jobs;
    st->send_jobs = NULL;
    while (cur != NULL) {
        LnvWlSendJob_ *next = cur->next;
        (void)close(cur->fd);
        free(cur->bytes);
        free(cur);
        cur = next;
    }
    lnv_wl_refresh_pending_flag_(st);
}

/* ==== wl_pointer / wl_touch listeners (real serial tracking only) ============================= */

static void lnv_wl_ptr_enter_(void *data, struct wl_pointer *ptr, uint32_t serial,
                              struct wl_surface *surface, lnv_wl_fixed_t_ sx, lnv_wl_fixed_t_ sy)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(ptr);
    LNV_UNUSED(serial);
    LNV_UNUSED(sx);
    LNV_UNUSED(sy);
    st->pointer_surface = surface;
}

static void lnv_wl_ptr_leave_(void *data, struct wl_pointer *ptr, uint32_t serial,
                              struct wl_surface *surface)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(ptr);
    LNV_UNUSED(serial);
    if (st->active_source != NULL) {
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
    LNV_UNUSED(ptr);
    LNV_UNUSED(time);
    LNV_UNUSED(button);
    if (state == LNV_WL_POINTER_BTN_PRESSED_) {
        st->pointer_buttons++;
        st->has_serial = true;
        st->serial_kind = LNV_WL_SERIAL_POINTER_;
        st->serial_value = serial;
        st->serial_surface = st->pointer_surface;
    } else {
        if (st->pointer_buttons > 0u) st->pointer_buttons--;
        if (st->pointer_buttons == 0u && st->serial_kind == LNV_WL_SERIAL_POINTER_) {
            st->has_serial = false;
            st->serial_surface = NULL;
            st->serial_kind = LNV_WL_SERIAL_NONE_;
        }
        /* If compositor ignored start_drag (release raced threshold without pointer leave),
         * schedule a short unacked cancellation deadline so active_drag_id never sticks. */
        if (st->active_src_ctx != NULL && !st->drag_saw_leave &&
            !st->active_src_ctx->drop_performed && st->pointer_buttons == 0u &&
            st->unacked_release_deadline_ns == 0) {
            st->unacked_release_deadline_ns = lnv_time_now_ns() + LNV_WL_UNACKED_RELEASE_MS_ * LNV_NS_PER_MS;
        }
    }
}

static void lnv_wl_ptr_axis_(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, lnv_wl_fixed_t_ v)
{ LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(t); LNV_UNUSED(a); LNV_UNUSED(v); }
static void lnv_wl_ptr_frame_(void *d, struct wl_pointer *p)
{ LNV_UNUSED(d); LNV_UNUSED(p); }
static void lnv_wl_ptr_axis_src_(void *d, struct wl_pointer *p, uint32_t s)
{ LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(s); }
static void lnv_wl_ptr_axis_stop_(void *d, struct wl_pointer *p, uint32_t t, uint32_t a)
{ LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(t); LNV_UNUSED(a); }
static void lnv_wl_ptr_axis_disc_(void *d, struct wl_pointer *p, uint32_t a, int32_t n)
{ LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(a); LNV_UNUSED(n); }
static void lnv_wl_ptr_axis_v120_(void *d, struct wl_pointer *p, uint32_t a, int32_t n)
{ LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(a); LNV_UNUSED(n); }
static void lnv_wl_ptr_axis_dir_(void *d, struct wl_pointer *p, uint32_t a, uint32_t r)
{ LNV_UNUSED(d); LNV_UNUSED(p); LNV_UNUSED(a); LNV_UNUSED(r); }

static const LnvWlPointerListener_ lnv_wl_pointer_listener_ = {
    lnv_wl_ptr_enter_, lnv_wl_ptr_leave_, lnv_wl_ptr_motion_, lnv_wl_ptr_button_,
    lnv_wl_ptr_axis_, lnv_wl_ptr_frame_, lnv_wl_ptr_axis_src_, lnv_wl_ptr_axis_stop_,
    lnv_wl_ptr_axis_disc_, lnv_wl_ptr_axis_v120_, lnv_wl_ptr_axis_dir_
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
    if (st->active_src_ctx != NULL && !st->drag_saw_leave &&
        !st->active_src_ctx->drop_performed && st->touch_count == 0u &&
        st->unacked_release_deadline_ns == 0) {
        st->unacked_release_deadline_ns = lnv_time_now_ns() + LNV_WL_UNACKED_RELEASE_MS_ * LNV_NS_PER_MS;
    }
}

static void lnv_wl_touch_motion_(void *d, struct wl_touch *tu, uint32_t tm, int32_t id,
                                 lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y)
{ LNV_UNUSED(d); LNV_UNUSED(tu); LNV_UNUSED(tm); LNV_UNUSED(id); LNV_UNUSED(x); LNV_UNUSED(y); }
static void lnv_wl_touch_frame_(void *d, struct wl_touch *tu)
{ LNV_UNUSED(d); LNV_UNUSED(tu); }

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
    if (st->active_source != NULL) {
        st->drag_saw_leave = true;
    }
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

/* ==== wl_data_device listener (lazy lifetime; handles self-drop on Weston) ================= */

static void lnv_wl_push_self_ev_(LnvWlDragState_ *st, LnvEventType type, uint32_t wid,
                                 float x, float y, char *owned_text)
{
    LnvWlSelfDropEv_ *node;
    if (st == NULL || !st->self_ev_mu_ok) {
        free(owned_text);
        return;
    }
    node = (LnvWlSelfDropEv_ *)calloc(1u, sizeof(LnvWlSelfDropEv_));
    if (node == NULL) {
        free(owned_text);
        return;
    }
    node->type = type;
    node->window_id = wid;
    node->x = x;
    node->y = y;
    node->text = owned_text;
    lnv_mutex_lock(&st->self_ev_mu);
    if (st->self_ev_tail != NULL) st->self_ev_tail->next = node;
    else st->self_ev_head = node;
    st->self_ev_tail = node;
    lnv_mutex_unlock(&st->self_ev_mu);
}

static void lnv_wl_drain_self_evs_(LnvPlatform *p, LnvWlDragState_ *st)
{
    LnvWlSelfDropEv_ *list = NULL;
    if (st == NULL || !st->self_ev_mu_ok) return;
    lnv_mutex_lock(&st->self_ev_mu);
    list = st->self_ev_head;
    st->self_ev_head = NULL;
    st->self_ev_tail = NULL;
    lnv_mutex_unlock(&st->self_ev_mu);
    while (list != NULL) {
        LnvWlSelfDropEv_ *cur = list;
        LnvEvent ev;
        list = cur->next;
        memset(&ev, 0, sizeof(ev));
        ev.type = cur->type;
        ev.window_id = cur->window_id;
        ev.timestamp_ns = lnv_time_now_ns();
        ev.u.drop.x = cur->x;
        ev.u.drop.y = cur->y;
        if (cur->text != NULL) {
            const char *s = cur->text;
            (void)lnv_platform_queue_event_(p, &ev, &s, 1u);
            free(cur->text);
        } else {
            (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
        }
        free(cur);
    }
}

static void lnv_wl_free_self_evs_(LnvWlDragState_ *st)
{
    LnvWlSelfDropEv_ *list = NULL;
    if (st == NULL || !st->self_ev_mu_ok) return;
    lnv_mutex_lock(&st->self_ev_mu);
    list = st->self_ev_head;
    st->self_ev_head = NULL;
    st->self_ev_tail = NULL;
    lnv_mutex_unlock(&st->self_ev_mu);
    while (list != NULL) {
        LnvWlSelfDropEv_ *cur = list;
        list = cur->next;
        free(cur->text);
        free(cur);
    }
}

static uint32_t lnv_wl_find_self_wid_(const LnvWlDragState_ *st, struct wl_surface *surface)
{
    uint32_t i;
    if (st == NULL || surface == NULL || st->self_wins == NULL) return 0u;
    for (i = 0u; i < st->self_win_count; ++i) {
        if (st->self_wins[i].surface == surface) return st->self_wins[i].window_id;
    }
    return 0u;
}

static void lnv_wl_self_accept_offer_(LnvWlDragState_ *st)
{
    const char *mime = NULL;
    uint32_t acts = st->self_wl_actions;
    uint32_t pref;
    if (st->dnd_offer == NULL) return;
    if (st->self_has_files) mime = "text/uri-list";
    else if (st->self_has_text) mime = "text/plain;charset=utf-8";
    if (mime == NULL) return;
    pref = ((acts & LNV_WL_DND_ACTION_COPY_) != 0u) ? LNV_WL_DND_ACTION_COPY_ : LNV_WL_DND_ACTION_MOVE_;
    if (acts == 0u) {
        acts = LNV_WL_DND_ACTION_COPY_;
        pref = LNV_WL_DND_ACTION_COPY_;
    }
    st->api.proxy_marshal((struct wl_proxy *)st->dnd_offer, LNV_WL_DATA_OFFER_ACCEPT_,
                          st->dnd_enter_serial, mime);
    if (st->api.proxy_get_version((struct wl_proxy *)st->dnd_offer) >= 3u) {
        st->api.proxy_marshal((struct wl_proxy *)st->dnd_offer, LNV_WL_DATA_OFFER_SET_ACTIONS_,
                              acts, pref);
    }
    if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
}

static void lnv_wl_dd_offer_(void *data, struct wl_data_device *dev, struct wl_data_offer *id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev);
    if (st->pending_offer != NULL && st->pending_offer != id) {
        lnv_wl_offer_destroy_(&st->api, st->pending_offer);
    }
    st->pending_offer = id;
}

static void lnv_wl_dd_enter_(void *data, struct wl_data_device *dev, uint32_t serial,
                             struct wl_surface *surface, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y,
                             struct wl_data_offer *id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    uint32_t wid;
    LNV_UNUSED(dev);
    /* Do NOT destroy the active DnD offer on enter (destroying a focused offer can abort drags on
     * wlroots); hold it until leave/drop/replacement. */
    if (st->pending_offer == id) st->pending_offer = NULL;
    if (st->dnd_offer != NULL && st->dnd_offer != id) {
        lnv_wl_offer_destroy_(&st->api, st->dnd_offer);
    }
    st->dnd_offer = id;
    st->dnd_target_wid = 0u;
    wid = lnv_wl_find_self_wid_(st, surface);
    if (wid != 0u && st->active_src_ctx != NULL && (st->self_has_files || st->self_has_text)) {
        st->dnd_target_wid = wid;
        st->dnd_enter_serial = serial;
        st->dnd_x = (float)((double)x / 256.0);
        st->dnd_y = (float)((double)y / 256.0);
        lnv_wl_self_accept_offer_(st);
        lnv_wl_push_self_ev_(st, LNV_EVENT_DROP_POSITION, wid, st->dnd_x, st->dnd_y, NULL);
        lnv_wl_push_wake_(st->wake_type);
    }
}

static void lnv_wl_dd_leave_(void *data, struct wl_data_device *dev)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev);
    if (st->dnd_target_wid != 0u) {
        lnv_wl_push_self_ev_(st, LNV_EVENT_DROP_COMPLETE, st->dnd_target_wid,
                             st->dnd_x, st->dnd_y, NULL);
        st->dnd_target_wid = 0u;
        lnv_wl_push_wake_(st->wake_type);
    }
    if (st->dnd_offer != NULL) {
        lnv_wl_offer_destroy_(&st->api, st->dnd_offer);
        st->dnd_offer = NULL;
    }
}

static void lnv_wl_dd_motion_(void *data, struct wl_data_device *dev, uint32_t t,
                              lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev); LNV_UNUSED(t);
    if (st->dnd_target_wid != 0u && st->dnd_offer != NULL) {
        st->dnd_x = (float)((double)x / 256.0);
        st->dnd_y = (float)((double)y / 256.0);
        lnv_wl_self_accept_offer_(st);
        lnv_wl_push_self_ev_(st, LNV_EVENT_DROP_POSITION, st->dnd_target_wid,
                             st->dnd_x, st->dnd_y, NULL);
        lnv_wl_push_wake_(st->wake_type);
    }
}

static void lnv_wl_dd_drop_(void *data, struct wl_data_device *dev)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev);
    if (st->dnd_target_wid != 0u && st->dnd_offer != NULL &&
        st->active_src_ctx != NULL && st->active_src_ctx->shell != NULL) {
        uint32_t wid = st->dnd_target_wid;
        LnvDragShell_ *shell = st->active_src_ctx->shell;
        lnv_wl_push_self_ev_(st, LNV_EVENT_DROP_BEGIN, wid, st->dnd_x, st->dnd_y, NULL);
        if (st->self_has_files) {
            char *files_buf = NULL;
            uint32_t file_count = 0u;
            if (lnv_drag_shell_copy_files_malloc_(shell, &files_buf, &file_count) && files_buf != NULL) {
                size_t off = 0u;
                uint32_t fi;
                for (fi = 0u; fi < file_count; ++fi) {
                    const char *fp = files_buf + off;
                    size_t flen = strlen(fp);
                    char *dup = (char *)malloc(flen + 1u);
                    if (dup != NULL) {
                        memcpy(dup, fp, flen + 1u);
                        lnv_wl_push_self_ev_(st, LNV_EVENT_DROP_FILE, wid, st->dnd_x, st->dnd_y, dup);
                    }
                    off += flen + 1u;
                }
                free(files_buf);
            }
        } else if (st->self_has_text) {
            char *txt = NULL;
            size_t tlen = 0u;
            if (lnv_drag_shell_copy_text_malloc_(shell, &txt, &tlen) && txt != NULL) {
                lnv_wl_push_self_ev_(st, LNV_EVENT_DROP_TEXT, wid, st->dnd_x, st->dnd_y, txt);
            } else {
                free(txt);
            }
        }
        lnv_wl_push_self_ev_(st, LNV_EVENT_DROP_COMPLETE, wid, st->dnd_x, st->dnd_y, NULL);
        if (st->api.proxy_get_version((struct wl_proxy *)st->dnd_offer) >= 3u) {
            st->api.proxy_marshal((struct wl_proxy *)st->dnd_offer, LNV_WL_DATA_OFFER_FINISH_);
            if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
        }
        lnv_wl_push_wake_(st->wake_type);
    }
    st->dnd_target_wid = 0u;
    if (st->dnd_offer != NULL) {
        lnv_wl_offer_destroy_(&st->api, st->dnd_offer);
        st->dnd_offer = NULL;
    }
}

static void lnv_wl_dd_selection_(void *data, struct wl_data_device *dev, struct wl_data_offer *id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev);
    if (st->pending_offer == id) st->pending_offer = NULL;
    if (st->sel_offer != NULL && st->sel_offer != id) {
        lnv_wl_offer_destroy_(&st->api, st->sel_offer);
    }
    st->sel_offer = id;
}

static const LnvWlDataDeviceListener_ lnv_wl_dd_listener_ = {
    lnv_wl_dd_offer_, lnv_wl_dd_enter_, lnv_wl_dd_leave_, lnv_wl_dd_motion_,
    lnv_wl_dd_drop_, lnv_wl_dd_selection_
};

/* ==== wl_registry listener ==================================================================== */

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
    }
}

static void lnv_wl_destroy_offers_(LnvWlDragState_ *st)
{
    if (st->pending_offer != NULL) {
        lnv_wl_offer_destroy_(&st->api, st->pending_offer);
        st->pending_offer = NULL;
    }
    if (st->dnd_offer != NULL) {
        lnv_wl_offer_destroy_(&st->api, st->dnd_offer);
        st->dnd_offer = NULL;
    }
    if (st->sel_offer != NULL) {
        lnv_wl_offer_destroy_(&st->api, st->sel_offer);
        st->sel_offer = NULL;
    }
}

static void lnv_wl_reg_global_remove_(void *data, struct wl_registry *reg, uint32_t name)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(reg);
    if (st->seat != NULL && name == st->seat_name) {
        if (st->active_src_ctx != NULL) {
            lnv_wl_complete_ctx_(st->active_src_ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
        }
        lnv_wl_destroy_offers_(st);
        if (st->data_device != NULL) {
            lnv_wl_destroy_proxy_(&st->api, st->data_device, LNV_WL_DATA_DEVICE_RELEASE_, 2u);
            st->data_device = NULL;
        }
        if (st->pointer != NULL) {
            lnv_wl_destroy_proxy_(&st->api, st->pointer, LNV_WL_POINTER_RELEASE_, 3u);
            st->pointer = NULL;
        }
        if (st->touch != NULL) {
            lnv_wl_destroy_proxy_(&st->api, st->touch, LNV_WL_TOUCH_RELEASE_, 3u);
            st->touch = NULL;
        }
        lnv_wl_destroy_proxy_(&st->api, st->seat, LNV_WL_SEAT_RELEASE_, 5u);
        st->seat = NULL;
        st->seat_name = 0u;
        st->has_serial = false;
        st->serial_surface = NULL;
        st->serial_kind = LNV_WL_SERIAL_NONE_;
    } else if (st->ddm != NULL && name == st->ddm_name) {
        if (st->active_src_ctx != NULL) {
            lnv_wl_complete_ctx_(st->active_src_ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
        }
        lnv_wl_destroy_offers_(st);
        if (st->data_device != NULL) {
            lnv_wl_destroy_proxy_(&st->api, st->data_device, LNV_WL_DATA_DEVICE_RELEASE_, 2u);
            st->data_device = NULL;
        }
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
    }
}

static const LnvWlRegistryListener_ lnv_wl_registry_listener_ = {
    lnv_wl_reg_global_, lnv_wl_reg_global_remove_
};

/* ==== wl_data_source listener (copy under lock, async non-blocking pipe write) =============== */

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
    size_t off = 0u;
    int flags;
    int wr;
    LNV_UNUSED(src);
    if (fd < 0) return;
    if (ctx == NULL || ctx->shell == NULL || mime_type == NULL ||
        !lnv_drag_shell_copy_format_malloc_(ctx->shell, mime_type, &bytes, &len)) {
        (void)close((int)fd);
        return;
    }
    if (len == 0u || bytes == NULL) {
        free(bytes);
        (void)close((int)fd);
        return;
    }
    /* Lock is already released; perform non-blocking write from independent malloc buffer. */
    flags = fcntl((int)fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl((int)fd, F_SETFL, flags | O_NONBLOCK);
    wr = lnv_wl_write_chunk_nonblock_((int)fd, bytes, len, &off);
    if (wr == 0 && ctx->owner != NULL) {
        LnvWlSendJob_ *job = (LnvWlSendJob_ *)calloc(1u, sizeof(LnvWlSendJob_));
        if (job != NULL) {
            job->fd = (int)fd;
            job->bytes = bytes;
            job->len = len;
            job->off = off;
            job->deadline_ns = lnv_time_now_ns() + LNV_WL_SEND_IDLE_TIMEOUT_MS_ * LNV_NS_PER_MS;
            job->next = ctx->owner->send_jobs;
            ctx->owner->send_jobs = job;
            lnv_wl_refresh_pending_flag_(ctx->owner);
            return;
        }
    }
    /* Completed, fatal error (EPIPE), or OOM: close fd cleanly (never send partial as complete). */
    free(bytes);
    (void)close((int)fd);
}

static void lnv_wl_ds_cancelled_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL) {
        ctx->saw_source_event = true;
        lnv_wl_complete_ctx_(ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
    }
}

static void lnv_wl_ds_drop_performed_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL) {
        ctx->saw_source_event = true;
        ctx->drop_performed = true;
        ctx->drop_finish_deadline_ns = lnv_time_now_ns() + LNV_WL_DROP_FINISH_TIMEOUT_MS_ * LNV_NS_PER_MS;
        if (ctx->owner != NULL) ctx->owner->unacked_release_deadline_ns = 0;
    }
}

static void lnv_wl_ds_finished_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LnvDragAction act;
    LNV_UNUSED(src);
    if (ctx == NULL || ctx->shell == NULL) return;
    ctx->saw_source_event = true;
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
    size_t bytes = 0u;
    size_t stride = 0u;
    int fd;
    uint8_t *map;
    size_t i, px_count;
    struct wl_shm_pool *pool;
    struct wl_buffer *buf;
    struct wl_surface *surf;
    uint32_t comp_ver, shm_ver;
    int32_t buf_scale;
    int32_t logical_w, logical_h;

    memset(out_info, 0, sizeof(*out_info));
    if (st->compositor == NULL || st->shm == NULL) return false;
    if (!lnv_drag_shell_copy_preview_malloc_(shell, &pw, &ph, &hx, &hy, &rgba, &bytes)) {
        return false;
    }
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
    /* WL_SHM_FORMAT_ARGB8888 is premultiplied BGRA bytes on little-endian hosts. */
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

/* ==== Private queue dispatch & background worker (active only while drag / send_jobs live) ==== */

static void lnv_wl_check_deadlines_(LnvWlDragState_ *st)
{
    int64_t now = lnv_time_now_ns();
    if (st->active_src_ctx == NULL) return;
    if (st->unacked_release_deadline_ns > 0 && now >= st->unacked_release_deadline_ns) {
        lnv_wl_complete_ctx_(st->active_src_ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
        return;
    }
    if (st->active_src_ctx->drop_finish_deadline_ns > 0 &&
        now >= st->active_src_ctx->drop_finish_deadline_ns &&
        st->send_jobs == NULL) {
        lnv_wl_complete_ctx_(st->active_src_ctx, LNV_DRAG_ACTION_NONE, LNV_OK, false);
    }
}

static void lnv_wl_dispatch_nonblocking_(LnvWlDragState_ *st)
{
    while (st->api.display_dispatch_queue_pending(st->dpy, st->queue) > 0) {
    }
    if (st->api.display_prepare_read_queue != NULL &&
        st->api.display_read_events != NULL &&
        st->api.display_cancel_read != NULL &&
        st->dpy_fd >= 0) {
        if (st->api.display_prepare_read_queue(st->dpy, st->queue) == 0) {
            struct pollfd pfd;
            pfd.fd = st->dpy_fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (poll(&pfd, 1u, 0) > 0 && (pfd.revents & POLLIN) != 0) {
                (void)st->api.display_read_events(st->dpy);
            } else {
                st->api.display_cancel_read(st->dpy);
            }
            while (st->api.display_dispatch_queue_pending(st->dpy, st->queue) > 0) {
            }
        }
    }
}

static void lnv_wl_worker_fn_(void *user)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)user;
    while (lnv_atomic_load_u32(&st->worker_stop, LNV_ORDER_ACQUIRE) == 0u) {
        bool drained = false;
        while (st->api.display_dispatch_queue_pending(st->dpy, st->queue) > 0) {
            drained = true;
        }
        if (!drained && st->api.display_prepare_read_queue != NULL &&
            st->api.display_read_events != NULL &&
            st->api.display_cancel_read != NULL &&
            st->dpy_fd >= 0) {
            if (st->api.display_prepare_read_queue(st->dpy, st->queue) == 0) {
                struct pollfd pfds[2];
                nfds_t nfds = 1u;
                int timeout_ms = st->send_jobs != NULL ? 2 : LNV_WL_WORKER_POLL_MS_;
                pfds[0].fd = st->dpy_fd;
                pfds[0].events = POLLIN;
                pfds[0].revents = 0;
                if (st->wake_pipe[0] >= 0) {
                    pfds[1].fd = st->wake_pipe[0];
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
                    while (read(st->wake_pipe[0], scratch, sizeof(scratch)) > 0) {
                    }
                }
                while (st->api.display_dispatch_queue_pending(st->dpy, st->queue) > 0) {
                }
            }
        } else if (!drained) {
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
        lnv_wl_step_send_jobs_(st);
        lnv_wl_check_deadlines_(st);
        lnv_wl_refresh_pending_flag_(st);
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
    if (st->wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t wr = write(st->wake_pipe[1], &b, 1u);
        LNV_UNUSED(wr);
    }
    lnv_thread_join(st->worker);
    st->worker = NULL;
    st->worker_running = false;
}

static void lnv_wl_clear_active_(LnvWlDragState_ *st)
{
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
    /* Release lazy wl_data_device when drag ends so SDL3's wl_data_device remains the sole
     * active data device for external drops and clipboard selection on Weston/mutter. */
    lnv_wl_destroy_offers_(st);
    if (st->data_device != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->data_device, LNV_WL_DATA_DEVICE_RELEASE_, 2u);
        st->data_device = NULL;
    }
    free(st->self_wins);
    st->self_wins = NULL;
    st->self_win_count = 0u;
    st->self_has_files = false;
    st->self_has_text = false;
    st->self_wl_actions = 0u;
    st->dnd_target_wid = 0u;
    st->drag_saw_leave = false;
    st->unacked_release_deadline_ns = 0;
    lnv_wl_refresh_pending_flag_(st);
}

void *lnv_wayland_drag_init_(LnvPlatform *p, uint32_t wake_type)
{
    struct wl_display *dpy;
    void *lib;
    LnvWlDragState_ *st;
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
    st->wake_pipe[0] = -1;
    st->wake_pipe[1] = -1;
    if (lnv_mutex_init(&st->self_ev_mu) == LNV_OK) {
        st->self_ev_mu_ok = true;
    }
    if (!lnv_wl_load_api_(lib, &st->api)) {
        if (st->self_ev_mu_ok) lnv_mutex_destroy(&st->self_ev_mu);
        lnv_free(p->allocator, st, sizeof(LnvWlDragState_), LNV_ALIGNOF(LnvWlDragState_));
        return NULL;
    }
    if (st->api.display_get_fd != NULL) {
        st->dpy_fd = st->api.display_get_fd(dpy);
    }
    if (pipe2(st->wake_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        st->wake_pipe[0] = -1;
        st->wake_pipe[1] = -1;
    }
    st->queue = st->api.display_create_queue(dpy);
    if (st->queue == NULL) {
        if (st->wake_pipe[0] >= 0) (void)close(st->wake_pipe[0]);
        if (st->wake_pipe[1] >= 0) (void)close(st->wake_pipe[1]);
        lnv_free(p->allocator, st, sizeof(LnvWlDragState_), LNV_ALIGNOF(LnvWlDragState_));
        return NULL;
    }
    st->dpy_wrapper = st->api.proxy_create_wrapper(dpy);
    if (st->dpy_wrapper == NULL) {
        st->api.event_queue_destroy(st->queue);
        if (st->wake_pipe[0] >= 0) (void)close(st->wake_pipe[0]);
        if (st->wake_pipe[1] >= 0) (void)close(st->wake_pipe[1]);
        lnv_free(p->allocator, st, sizeof(LnvWlDragState_), LNV_ALIGNOF(LnvWlDragState_));
        return NULL;
    }
    st->api.proxy_set_queue((struct wl_proxy *)st->dpy_wrapper, st->queue);
    st->registry = (struct wl_registry *)((st->api.proxy_marshal_flags != NULL)
                                              ? st->api.proxy_marshal_flags(
                                                    (struct wl_proxy *)st->dpy_wrapper,
                                                    LNV_WL_DISPLAY_GET_REGISTRY_,
                                                    st->api.registry_iface, 1u, 0u, NULL)
                                              : st->api.proxy_marshal_constructor_versioned(
                                                    (struct wl_proxy *)st->dpy_wrapper,
                                                    LNV_WL_DISPLAY_GET_REGISTRY_,
                                                    st->api.registry_iface, 1u, NULL));
    if (st->registry == NULL) {
        lnv_wayland_drag_destroy_(p, st);
        return NULL;
    }
    (void)lnv_wl_add_listener_(&st->api, (struct wl_proxy *)st->registry, &lnv_wl_registry_listener_, st);
    (void)st->api.display_roundtrip_queue(dpy, st->queue);
    /* Do NOT create wl_data_device here: Weston routes DnD/selection exclusively to the newest
     * wl_data_device on the seat, which would starve SDL3's external drops while idle. Create it
     * lazily inside start_drag and destroy it in clear_active_. */
    if (st->seat != NULL) {
        (void)st->api.display_roundtrip_queue(dpy, st->queue);
    }
    return st;
}

void lnv_wayland_drag_destroy_(LnvPlatform *p, void *state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    if (st == NULL) return;
    lnv_wl_stop_worker_(st);
    lnv_wl_free_all_send_jobs_(st);
    lnv_wl_clear_active_(st);
    lnv_wl_free_self_evs_(st);
    lnv_wl_destroy_offers_(st);
    if (st->self_ev_mu_ok) {
        lnv_mutex_destroy(&st->self_ev_mu);
        st->self_ev_mu_ok = false;
    }
    if (st->data_device != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->data_device, LNV_WL_DATA_DEVICE_RELEASE_, 2u);
        st->data_device = NULL;
    }
    if (st->pointer != NULL) {
        lnv_wl_destroy_proxy_(&st->api, st->pointer, LNV_WL_POINTER_RELEASE_, 3u);
        st->pointer = NULL;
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
    if (st->registry != NULL) {
        st->api.proxy_destroy((struct wl_proxy *)st->registry);
        st->registry = NULL;
    }
    if (st->dpy_wrapper != NULL) {
        st->api.proxy_wrapper_destroy(st->dpy_wrapper);
        st->dpy_wrapper = NULL;
    }
    if (st->queue != NULL) {
        st->api.event_queue_destroy(st->queue);
        st->queue = NULL;
    }
    if (st->wake_pipe[0] >= 0) {
        (void)close(st->wake_pipe[0]);
        st->wake_pipe[0] = -1;
    }
    if (st->wake_pipe[1] >= 0) {
        (void)close(st->wake_pipe[1]);
        st->wake_pipe[1] = -1;
    }
    /* Intentionally keep libwayland-client.so.0 loaded to avoid dlclose TLS/atexit crashes. */
    lnv_free(p->allocator, st, sizeof(LnvWlDragState_), LNV_ALIGNOF(LnvWlDragState_));
}

bool lnv_wayland_drag_supported_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    /* ddm_ver >= 3 is required for dnd_drop_performed / dnd_finished / action negotiation. */
    return st != NULL && st->seat != NULL && st->ddm != NULL && st->ddm_ver >= 3u;
}

bool lnv_wayland_drag_has_pending_work_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    if (st == NULL) return false;
    return lnv_atomic_load_u32(&st->has_pending_work, LNV_ORDER_ACQUIRE) != 0u;
}

void lnv_wayland_drag_pump_(LnvPlatform *p, void *state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    uint64_t drag_id = 0ull;
    LnvDragAction action = LNV_DRAG_ACTION_NONE;
    LnvResult res = LNV_OK;
    bool accepted = false;
    if (st == NULL) return;

    if (!st->worker_running) {
        if (st->dpy != NULL && st->queue != NULL) {
            lnv_wl_dispatch_nonblocking_(st);
        }
        lnv_wl_step_send_jobs_(st);
        lnv_wl_check_deadlines_(st);
    }

    lnv_wl_drain_self_evs_(p, st);

    if (st->active_src_ctx != NULL && st->active_src_ctx->shell != NULL &&
        lnv_drag_shell_take_pending_complete_(st->active_src_ctx->shell,
                                              &drag_id, &action, &res, &accepted)) {
        lnv_wl_stop_worker_(st);
        lnv_wl_clear_active_(st);
        if (st->send_jobs != NULL) {
            lnv_wl_start_worker_(st);
        }
        lnv_platform_drag_finish_(p, drag_id, action, res, accepted);
    } else if (st->worker_running && st->active_src_ctx == NULL &&
               lnv_atomic_load_u32(&st->has_pending_work, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_wl_stop_worker_(st);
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
    if (st == NULL || st->dpy == NULL || st->queue == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_start_drag: Wayland client library unavailable");
    }
    if (st->worker_running && st->active_src_ctx == NULL) {
        lnv_wl_stop_worker_(st);
    }
    if (!st->worker_running) {
        lnv_wl_dispatch_nonblocking_(st);
    }
    if (st->seat == NULL || st->ddm == NULL || st->ddm_ver < 3u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_start_drag: compositor lacks wl_seat or wl_data_device_manager v3+");
    }
    if (src == NULL || payload == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_start_drag: invalid source window");
    }
    sdlWin = (SDL_Window *)lnv_sdl_window_handle_for_test_(src);
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: SDL window handle unavailable");
    }
    origin = (struct wl_surface *)SDL_GetPointerProperty(SDL_GetWindowProperties(sdlWin),
                                                         SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER,
                                                         NULL);
    if (origin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: Wayland wl_surface unavailable");
    }
    /* Strict RFC-0026 §4.2: NEVER fabricate a serial; require a real press on origin surface. */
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

    ds = (struct wl_data_source *)((st->api.proxy_marshal_flags != NULL)
                                      ? st->api.proxy_marshal_flags(
                                            (struct wl_proxy *)st->ddm,
                                            LNV_WL_DATA_DEVICE_MGR_CREATE_SOURCE_,
                                            st->api.ds_iface, st->ddm_ver, 0u, NULL)
                                      : st->api.proxy_marshal_constructor_versioned(
                                            (struct wl_proxy *)st->ddm,
                                            LNV_WL_DATA_DEVICE_MGR_CREATE_SOURCE_,
                                            st->api.ds_iface, st->ddm_ver, NULL));
    if (ds == NULL) {
        free(ctx);
        lnv_drag_shell_unbind_(shell);
        lnv_drag_shell_release_(shell);
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: wl_data_source creation failed");
    }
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

    /* Snapshot our open windows so our lazy wl_data_device can handle same-process drops. */
    {
        uint32_t wc = 0u;
        LnvPlatformWindow *iter;
        for (iter = p->windows; iter != NULL; iter = iter->next) {
            if (!iter->deferred_destroy && !iter->native_lost) wc++;
        }
        if (wc > 0u) {
            LnvWlSelfWin_ *sws = (LnvWlSelfWin_ *)calloc(wc, sizeof(LnvWlSelfWin_));
            if (sws != NULL) {
                uint32_t k = 0u;
                for (iter = p->windows; iter != NULL && k < wc; iter = iter->next) {
                    SDL_Window *sw;
                    struct wl_surface *ws;
                    if (iter->deferred_destroy || iter->native_lost) continue;
                    sw = (SDL_Window *)lnv_sdl_window_handle_for_test_(iter);
                    if (sw == NULL) continue;
                    ws = (struct wl_surface *)SDL_GetPointerProperty(
                        SDL_GetWindowProperties(sw), SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
                    if (ws != NULL) {
                        sws[k].surface = ws;
                        sws[k].window_id = iter->id;
                        k++;
                    }
                }
                free(st->self_wins);
                st->self_wins = sws;
                st->self_win_count = k;
            }
        }
    }
    st->self_has_files = (payload->file_count > 0u);
    st->self_has_text = (payload->text_utf8 != NULL && payload->text_bytes > 0u);
    st->self_wl_actions = wl_actions;
    st->dnd_target_wid = 0u;

    /* Create wl_data_device lazily only for the duration of this outgoing drag. */
    if (st->data_device == NULL) {
        struct wl_proxy *ddp = (st->api.proxy_marshal_flags != NULL)
                                   ? st->api.proxy_marshal_flags(
                                         (struct wl_proxy *)st->ddm,
                                         LNV_WL_DATA_DEVICE_MGR_GET_DEVICE_,
                                         st->api.dd_iface, st->ddm_ver, 0u, NULL, st->seat)
                                   : st->api.proxy_marshal_constructor_versioned(
                                         (struct wl_proxy *)st->ddm,
                                         LNV_WL_DATA_DEVICE_MGR_GET_DEVICE_,
                                         st->api.dd_iface, st->ddm_ver, NULL, st->seat);
        if (ddp == NULL) {
            lnv_wl_destroy_proxy_(&st->api, ds, LNV_WL_DATA_SOURCE_DESTROY_, 1u);
            if (icon_info.surface != NULL) lnv_wl_destroy_proxy_(&st->api, icon_info.surface, LNV_WL_SURFACE_DESTROY_, 1u);
            if (icon_info.buffer != NULL) lnv_wl_destroy_proxy_(&st->api, icon_info.buffer, LNV_WL_BUFFER_DESTROY_, 1u);
            free(st->self_wins);
            st->self_wins = NULL;
            st->self_win_count = 0u;
            free(ctx);
            lnv_drag_shell_unbind_(shell);
            lnv_drag_shell_release_(shell);
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: wl_data_device creation failed");
        }
        st->data_device = (struct wl_data_device *)ddp;
        (void)lnv_wl_add_listener_(&st->api, ddp, &lnv_wl_dd_listener_, st);
    }

    st->active_source = ds;
    st->active_src_ctx = ctx;
    st->icon_surface = icon_info.surface;
    st->icon_buffer = icon_info.buffer;
    st->drag_saw_leave = false;
    st->unacked_release_deadline_ns = 0;

    /* Start drag BEFORE attaching & committing icon surface so (-hx, -hy) offset takes effect. */
    st->api.proxy_marshal((struct wl_proxy *)st->data_device, LNV_WL_DATA_DEVICE_START_DRAG_,
                          ds, origin, st->icon_surface, st->serial_value);
    if (icon_info.surface != NULL) {
        lnv_wl_commit_icon_surface_(st, &icon_info);
    }
    st->has_serial = false;
    st->serial_surface = NULL;
    st->serial_kind = LNV_WL_SERIAL_NONE_;
    (void)st->api.display_flush(st->dpy);
    lnv_wl_refresh_pending_flag_(st);
    lnv_wl_start_worker_(st);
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
    lnv_wl_clear_active_(st);
    if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
    if (st->send_jobs != NULL) lnv_wl_start_worker_(st);
    lnv_platform_drag_finish_(p, drag_id, LNV_DRAG_ACTION_NONE, LNV_OK, false);
    return LNV_OK;
}

void lnv_wayland_cleanup_drag_(LnvPlatform *p, void *state, uint64_t drag_id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    LNV_UNUSED(p);
    LNV_UNUSED(drag_id);
    if (st == NULL) return;
    lnv_wl_stop_worker_(st);
    lnv_wl_clear_active_(st);
    if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
