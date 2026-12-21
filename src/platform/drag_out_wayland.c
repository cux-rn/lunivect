/*
 * Lunivect Platform - Linux Wayland wl_data_device.start_drag outgoing DnD (RFC-0026 §4.2).
 * SPDX-License-Identifier: MIT
 *
 * Loads libwayland-client.so.0 dynamically at runtime with zero hard link dependency and zero
 * Wayland header dependency (safe in C17 and C++17 unity/amalgamated builds). Attaches a
 * private wl_event_queue via wl_proxy_create_wrapper(wl_display) so SDL's default queue and
 * event loop are never disturbed. Tracks real compositor wl_pointer.button / wl_touch.down
 * press serials and NEVER fabricates a serial.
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
#define LNV_WL_SURFACE_COMMIT_                  6u
#define LNV_WL_DATA_OFFER_DESTROY_              2u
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

#define LNV_WL_SEND_TIMEOUT_MS_                 500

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

typedef struct LnvWlSourceCtx_ {
    LnvDragShell_ *shell;
    uint32_t ddm_version;
    bool target_accepted;
    bool drop_performed;
    LnvDragAction negotiated_action;
} LnvWlSourceCtx_;

typedef struct LnvWlDragState_ {
    void *lib;
    LnvWlApi_ api;
    struct wl_display *dpy;
    void *dpy_wrapper;
    struct wl_event_queue *queue;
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
    /* Real input press serial tracking (NEVER fabricated). */
    struct wl_surface *pointer_surface;
    uint32_t pointer_buttons;
    uint32_t touch_count;
    LnvWlSerialKind_ serial_kind;
    bool has_serial;
    uint32_t serial_value;
    struct wl_surface *serial_surface;
    /* Active drag session state. */
    struct wl_data_source *active_source;
    LnvWlSourceCtx_ *active_src_ctx;
    struct wl_surface *icon_surface;
    struct wl_buffer *icon_buffer;
} LnvWlDragState_;

static bool lnv_wl_load_sym_(void *lib, const char *name, void *out_ptr)
{
    void *sym = dlsym(lib, name);
    if (sym == NULL) return false;
    memcpy(out_ptr, &sym, sizeof(sym));
    return true;
}

static bool lnv_wl_load_api_(void *lib, LnvWlApi_ *api)
{
    void *opt_flags;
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

/* ==== wl_data_device listener (destroy offers we do not consume) ============================== */

static void lnv_wl_dd_offer_(void *d, struct wl_data_device *dev, struct wl_data_offer *id)
{ LNV_UNUSED(d); LNV_UNUSED(dev); LNV_UNUSED(id); }

static void lnv_wl_dd_enter_(void *data, struct wl_data_device *dev, uint32_t serial,
                             struct wl_surface *surface, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y,
                             struct wl_data_offer *id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev); LNV_UNUSED(serial); LNV_UNUSED(surface); LNV_UNUSED(x); LNV_UNUSED(y);
    lnv_wl_offer_destroy_(&st->api, id);
}

static void lnv_wl_dd_leave_(void *d, struct wl_data_device *dev) { LNV_UNUSED(d); LNV_UNUSED(dev); }
static void lnv_wl_dd_motion_(void *d, struct wl_data_device *dev, uint32_t t,
                              lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y)
{ LNV_UNUSED(d); LNV_UNUSED(dev); LNV_UNUSED(t); LNV_UNUSED(x); LNV_UNUSED(y); }
static void lnv_wl_dd_drop_(void *d, struct wl_data_device *dev) { LNV_UNUSED(d); LNV_UNUSED(dev); }

static void lnv_wl_dd_selection_(void *data, struct wl_data_device *dev, struct wl_data_offer *id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(dev);
    lnv_wl_offer_destroy_(&st->api, id);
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

static void lnv_wl_reg_global_remove_(void *data, struct wl_registry *reg, uint32_t name)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)data;
    LNV_UNUSED(reg);
    if (st->seat != NULL && name == st->seat_name) {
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

/* ==== wl_data_source listener (copy under lock, non-blocking SIGPIPE-safe write) ============== */

static void lnv_wl_write_fd_safe_(int fd, const uint8_t *bytes, size_t len)
{
    int flags;
    size_t off = 0u;
    int64_t deadline = lnv_time_now_ns() + (int64_t)LNV_WL_SEND_TIMEOUT_MS_ * LNV_NS_PER_MS;
    sigset_t pipe_set, old_set;
    bool masked = false;

    if (len == 0u || bytes == NULL) return;
    flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set) == 0) masked = true;

    while (off < len) {
        ssize_t n = write(fd, bytes + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            int64_t rem_ns = deadline - lnv_time_now_ns();
            int rem_ms;
            int pr;
            if (rem_ns <= 0) break;
            rem_ms = (int)(rem_ns / LNV_NS_PER_MS + 1);
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            pr = poll(&pfd, 1u, rem_ms);
            if (pr <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) break;
            continue;
        }
        break; /* EPIPE or fatal write error */
    }

    if (masked) {
        struct timespec zero;
        zero.tv_sec = 0;
        zero.tv_nsec = 0;
        (void)sigtimedwait(&pipe_set, NULL, &zero);
        (void)pthread_sigmask(SIG_SETMASK, &old_set, NULL);
    }
}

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
    if (ctx != NULL) ctx->target_accepted = (mime_type != NULL);
}

static void lnv_wl_ds_send_(void *data, struct wl_data_source *src,
                            const char *mime_type, int32_t fd)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    uint8_t *bytes = NULL;
    size_t len = 0u;
    LNV_UNUSED(src);
    if (fd < 0) return;
    if (ctx != NULL && ctx->shell != NULL && mime_type != NULL &&
        lnv_drag_shell_copy_format_malloc_(ctx->shell, mime_type, &bytes, &len)) {
        /* Lock is already released; write strictly from independent malloc buffer. */
        lnv_wl_write_fd_safe_((int)fd, bytes, len);
        free(bytes);
    }
    (void)close((int)fd);
}

static void lnv_wl_ds_cancelled_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL && ctx->shell != NULL) {
        (void)lnv_drag_shell_set_pending_complete_(ctx->shell, LNV_DRAG_ACTION_NONE,
                                                   LNV_OK, false, NULL);
    }
}

static void lnv_wl_ds_drop_performed_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL) ctx->drop_performed = true;
}

static void lnv_wl_ds_finished_(void *data, struct wl_data_source *src)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LnvDragAction act;
    LNV_UNUSED(src);
    if (ctx == NULL || ctx->shell == NULL) return;
    act = ctx->negotiated_action;
    if (act == LNV_DRAG_ACTION_NONE) {
        act = lnv_drag_xdnd_choose_action_(lnv_drag_shell_allowed_actions_(ctx->shell),
                                           LNV_DRAG_ACTION_COPY);
        if (act == LNV_DRAG_ACTION_LINK) act = LNV_DRAG_ACTION_COPY;
    }
    (void)lnv_drag_shell_set_pending_complete_(ctx->shell, act, LNV_OK, true, NULL);
}

static void lnv_wl_ds_action_(void *data, struct wl_data_source *src, uint32_t dnd_action)
{
    LnvWlSourceCtx_ *ctx = (LnvWlSourceCtx_ *)data;
    LNV_UNUSED(src);
    if (ctx != NULL) ctx->negotiated_action = lnv_wl_action_to_lnv_(dnd_action);
}

static const LnvWlDataSourceListener_ lnv_wl_ds_listener_ = {
    lnv_wl_ds_target_, lnv_wl_ds_send_, lnv_wl_ds_cancelled_,
    lnv_wl_ds_drop_performed_, lnv_wl_ds_finished_, lnv_wl_ds_action_
};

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

static struct wl_surface *lnv_wl_create_icon_surface_(LnvWlDragState_ *st, LnvDragShell_ *shell,
                                                      struct wl_buffer **out_buffer)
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

    *out_buffer = NULL;
    if (st->compositor == NULL || st->shm == NULL) return NULL;
    if (!lnv_drag_shell_copy_preview_malloc_(shell, &pw, &ph, &hx, &hy, &rgba, &bytes)) {
        return NULL;
    }
    if (pw == 0u || ph == 0u || rgba == NULL || lnv_mul_overflow_size((size_t)pw, 4u, &stride)) {
        free(rgba);
        return NULL;
    }
    px_count = (size_t)pw * (size_t)ph;
    if (bytes < px_count * 4u) {
        free(rgba);
        return NULL;
    }
    fd = lnv_wl_create_shm_fd_(bytes);
    if (fd < 0) {
        free(rgba);
        return NULL;
    }
    map = (uint8_t *)mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        (void)close(fd);
        free(rgba);
        return NULL;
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
    if (pool == NULL) return NULL;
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
    if (buf == NULL) return NULL;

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
        return NULL;
    }
    st->api.proxy_marshal((struct wl_proxy *)surf, LNV_WL_SURFACE_ATTACH_, buf, -hx, -hy);
    st->api.proxy_marshal((struct wl_proxy *)surf, LNV_WL_SURFACE_COMMIT_);
    *out_buffer = buf;
    return surf;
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
}

void *lnv_wayland_drag_init_(LnvPlatform *p, uint32_t wake_type)
{
    struct wl_display *dpy;
    void *lib;
    LnvWlDragState_ *st;
    LNV_UNUSED(wake_type);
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
    if (!lnv_wl_load_api_(lib, &st->api)) {
        lnv_free(p->allocator, st, sizeof(LnvWlDragState_), LNV_ALIGNOF(LnvWlDragState_));
        return NULL;
    }
    st->queue = st->api.display_create_queue(dpy);
    if (st->queue == NULL) {
        lnv_free(p->allocator, st, sizeof(LnvWlDragState_), LNV_ALIGNOF(LnvWlDragState_));
        return NULL;
    }
    st->dpy_wrapper = st->api.proxy_create_wrapper(dpy);
    if (st->dpy_wrapper == NULL) {
        st->api.event_queue_destroy(st->queue);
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

    if (st->seat != NULL && st->ddm != NULL) {
        struct wl_proxy *ddp = (st->api.proxy_marshal_flags != NULL)
                                   ? st->api.proxy_marshal_flags(
                                         (struct wl_proxy *)st->ddm,
                                         LNV_WL_DATA_DEVICE_MGR_GET_DEVICE_,
                                         st->api.dd_iface, st->ddm_ver, 0u, NULL, st->seat)
                                   : st->api.proxy_marshal_constructor_versioned(
                                         (struct wl_proxy *)st->ddm,
                                         LNV_WL_DATA_DEVICE_MGR_GET_DEVICE_,
                                         st->api.dd_iface, st->ddm_ver, NULL, st->seat);
        if (ddp != NULL) {
            st->data_device = (struct wl_data_device *)ddp;
            (void)lnv_wl_add_listener_(&st->api, ddp, &lnv_wl_dd_listener_, st);
        }
    }
    if (st->seat != NULL) {
        (void)st->api.display_roundtrip_queue(dpy, st->queue);
    }
    return st;
}

void lnv_wayland_drag_destroy_(LnvPlatform *p, void *state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    if (st == NULL) return;
    lnv_wl_clear_active_(st);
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
    /* Intentionally keep libwayland-client.so.0 loaded to avoid dlclose TLS/atexit crashes. */
    lnv_free(p->allocator, st, sizeof(LnvWlDragState_), LNV_ALIGNOF(LnvWlDragState_));
}

bool lnv_wayland_drag_supported_(const void *state)
{
    const LnvWlDragState_ *st = (const LnvWlDragState_ *)state;
    return st != NULL && st->seat != NULL && st->ddm != NULL && st->data_device != NULL;
}

void lnv_wayland_drag_pump_(LnvPlatform *p, void *state)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    uint64_t drag_id = 0ull;
    LnvDragAction action = LNV_DRAG_ACTION_NONE;
    LnvResult res = LNV_OK;
    bool accepted = false;
    if (st == NULL) return;
    if (st->dpy != NULL && st->queue != NULL) {
        (void)st->api.display_dispatch_queue_pending(st->dpy, st->queue);
    }
    if (st->active_src_ctx != NULL && st->active_src_ctx->shell != NULL &&
        lnv_drag_shell_take_pending_complete_(st->active_src_ctx->shell,
                                              &drag_id, &action, &res, &accepted)) {
        lnv_wl_clear_active_(st);
        lnv_platform_drag_finish_(p, drag_id, action, res, accepted);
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
    (void)st->api.display_dispatch_queue_pending(st->dpy, st->queue);
    if (st->seat == NULL || st->ddm == NULL || st->data_device == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_start_drag: compositor lacks wl_seat or wl_data_device_manager");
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

    shell = lnv_drag_shell_create_(drag_id, payload, 0u);
    if (shell == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
    }
    ctx = (LnvWlSourceCtx_ *)calloc(1u, sizeof(LnvWlSourceCtx_));
    if (ctx == NULL) {
        lnv_drag_shell_unbind_(shell);
        lnv_drag_shell_release_(shell);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
    }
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

    if (st->ddm_ver >= 3u) {
        LnvDragAction allowed = lnv_drag_shell_allowed_actions_(shell);
        if ((allowed & LNV_DRAG_ACTION_COPY) != 0u) wl_actions |= LNV_WL_DND_ACTION_COPY_;
        if ((allowed & LNV_DRAG_ACTION_MOVE) != 0u) wl_actions |= LNV_WL_DND_ACTION_MOVE_;
        if (wl_actions == 0u) wl_actions = LNV_WL_DND_ACTION_COPY_;
        st->api.proxy_marshal((struct wl_proxy *)ds, LNV_WL_DATA_SOURCE_SET_ACTIONS_, wl_actions);
    }

    st->active_source = ds;
    st->active_src_ctx = ctx;
    st->icon_surface = lnv_wl_create_icon_surface_(st, shell, &st->icon_buffer);
    st->api.proxy_marshal((struct wl_proxy *)st->data_device, LNV_WL_DATA_DEVICE_START_DRAG_,
                          ds, origin, st->icon_surface, st->serial_value);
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
    lnv_wl_clear_active_(st);
    if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
    lnv_platform_drag_finish_(p, drag_id, LNV_DRAG_ACTION_NONE, LNV_OK, false);
    return LNV_OK;
}

void lnv_wayland_cleanup_drag_(LnvPlatform *p, void *state, uint64_t drag_id)
{
    LnvWlDragState_ *st = (LnvWlDragState_ *)state;
    LNV_UNUSED(p);
    LNV_UNUSED(drag_id);
    if (st == NULL) return;
    lnv_wl_clear_active_(st);
    if (st->dpy != NULL) (void)st->api.display_flush(st->dpy);
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
