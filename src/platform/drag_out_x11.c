/*
 * Lunivect Platform - Linux X11 XDND v5 outgoing drag-and-drop (RFC-0026 §4.2).
 * SPDX-License-Identifier: MIT
 *
 * Loads libX11.so.6 dynamically at runtime with zero hard link dependency and zero Xlib header
 * macro pollution (safe in both C17 and C++17 unity/amalgamated builds). Uses a private unmapped
 * InputOnly selection-owner window so destroying the source window mid-drag never orphans
 * SelectionRequest / XdndStatus / XdndFinished delivery.
 */
#include "platform_internal.h"
#include "x11_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Minimal frozen X11 protocol constants & LP64/ILP32 ABI structures (no Xlib macro leaks). */
#define LNV_X11_BUTTON_RELEASE_     5
#define LNV_X11_MOTION_NOTIFY_      6
#define LNV_X11_DESTROY_NOTIFY_     17
#define LNV_X11_UNMAP_NOTIFY_       18
#define LNV_X11_MAP_NOTIFY_         19
#define LNV_X11_CONFIGURE_NOTIFY_   22
#define LNV_X11_PROPERTY_NOTIFY_    28
#define LNV_X11_SELECTION_CLEAR_    29
#define LNV_X11_SELECTION_REQUEST_  30
#define LNV_X11_SELECTION_NOTIFY_   31
#define LNV_X11_CLIENT_MESSAGE_     33
#define LNV_X11_GENERIC_EVENT_      35

#define LNV_X11_PROP_DELETE_        1

#define LNV_XI_KEY_PRESS_           2
#define LNV_XI_BUTTON_RELEASE_      5
#define LNV_XI_MOTION_              6
#define LNV_XI_MASTER_POINTER_      1
#define LNV_XI_ALL_MASTER_DEVICES_  1
#define LNV_XI_GRAB_MODE_ASYNC_     1
#define LNV_XI_GRAB_SUCCESS_        0
#define LNV_XI_ALREADY_GRABBED_     1

#define LNV_X11_NO_EVENT_MASK_      0L
#define LNV_X11_KEY_PRESS_MASK_     1L
#define LNV_X11_BUTTON_REL_MASK_    8L
#define LNV_X11_PTR_MOTION_MASK_    64L
#define LNV_X11_BTN_MOTION_MASK_    8192L
#define LNV_X11_STRUCT_NOTIFY_MASK_ 131072L
#define LNV_X11_PROP_CHANGE_MASK_   4194304L

#define LNV_X11_GRAB_MODE_ASYNC_    1
#define LNV_X11_GRAB_SUCCESS_       0
#define LNV_X11_GRAB_ALREADY_       1
#define LNV_X11_GRAB_INVALID_TIME_  2
#define LNV_X11_GRAB_NOT_VIEWABLE_  3

#define LNV_X11_PROP_MODE_REPLACE_  0
#define LNV_X11_IS_VIEWABLE_        2
#define LNV_X11_INPUT_ONLY_         2u
#define LNV_X11_ANY_PROP_TYPE_      0UL
#define LNV_X11_CURRENT_TIME_       0UL
#define LNV_X11_XA_ATOM_            4UL
#define LNV_X11_XA_WINDOW_          33UL
#define LNV_X11_XK_ESCAPE_          65307UL
#define LNV_X11_XDND_VERSION_       5L
#define LNV_X11_FINISH_TIMEOUT_NS_  (2000LL * LNV_NS_PER_MS)
#define LNV_X11_INCR_TIMEOUT_NS_    (5000LL * LNV_NS_PER_MS)
#define LNV_X11_TREE_CACHE_TTL_NS_  (100LL * LNV_NS_PER_MS)
#define LNV_X11_INCR_CHUNK_MAX_     (256u * 1024u)
#define LNV_X11_MAX_HIT_DEPTH_      64
#define LNV_X11_AWARE_CACHE_CAP_    128u

typedef unsigned long LnvX11Atom_;

typedef struct LnvX11AnyEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
} LnvX11AnyEvent_;

typedef struct LnvX11ButtonEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11Xid_ root;
    LnvX11Xid_ subwindow;
    unsigned long time;
    int x, y;
    int x_root, y_root;
    unsigned int state;
    unsigned int button;
    int same_screen;
} LnvX11ButtonEvent_;

typedef struct LnvX11MotionEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11Xid_ root;
    LnvX11Xid_ subwindow;
    unsigned long time;
    int x, y;
    int x_root, y_root;
    unsigned int state;
    char is_hint;
    int same_screen;
} LnvX11MotionEvent_;

typedef struct LnvX11PropertyEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11Atom_ atom;
    unsigned long time;
    int state;
} LnvX11PropertyEvent_;

typedef struct LnvX11SelectionClearEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11Atom_ selection;
    unsigned long time;
} LnvX11SelectionClearEvent_;

typedef struct LnvX11SelectionRequestEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ owner;
    LnvX11Xid_ requestor;
    LnvX11Atom_ selection;
    LnvX11Atom_ target;
    LnvX11Atom_ property;
    unsigned long time;
} LnvX11SelectionRequestEvent_;

typedef struct LnvX11SelectionEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ requestor;
    LnvX11Atom_ selection;
    LnvX11Atom_ target;
    LnvX11Atom_ property;
    unsigned long time;
} LnvX11SelectionEvent_;

typedef struct LnvX11ClientMessageEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11Atom_ message_type;
    int format;
    union {
        char b[20];
        short s[10];
        long l[5];
    } data;
} LnvX11ClientMessageEvent_;

typedef struct LnvX11DestroyWindowEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ event;
    LnvX11Xid_ window;
} LnvX11DestroyWindowEvent_;

typedef struct LnvX11GenericEventCookie_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    int extension;
    int evtype;
    unsigned int cookie;
    void *data;
} LnvX11GenericEventCookie_;

typedef struct LnvX11XIEventMask_ {
    int deviceid;
    int mask_len;
    unsigned char *mask;
} LnvX11XIEventMask_;

typedef struct LnvX11XIDeviceInfo_ {
    int deviceid;
    char *name;
    int use;
    int attachment;
    int enabled;
    int num_classes;
    void **classes;
} LnvX11XIDeviceInfo_;

typedef struct LnvX11XIDeviceEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    int extension;
    int evtype;
    unsigned long time;
    int deviceid;
    int sourceid;
    int detail;
    LnvX11Xid_ root;
    LnvX11Xid_ event;
    LnvX11Xid_ child;
    double root_x;
    double root_y;
    double event_x;
    double event_y;
    int flags;
} LnvX11XIDeviceEvent_;

typedef union LnvX11Event_ {
    int type;
    LnvX11AnyEvent_ xany;
    LnvX11KeyEvent_ xkey;
    LnvX11ButtonEvent_ xbutton;
    LnvX11MotionEvent_ xmotion;
    LnvX11DestroyWindowEvent_ xdestroywindow;
    LnvX11PropertyEvent_ xproperty;
    LnvX11SelectionClearEvent_ xselectionclear;
    LnvX11SelectionRequestEvent_ xselectionrequest;
    LnvX11SelectionEvent_ xselection;
    LnvX11ClientMessageEvent_ xclient;
    LnvX11GenericEventCookie_ xcookie;
    long pad[24];
} LnvX11Event_;

typedef struct LnvX11WindowAttributes_ {
    int x, y;
    int width, height;
    int border_width;
    int depth;
    void *visual;
    LnvX11Xid_ root;
    int cls;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    int save_under;
    LnvX11Xid_ colormap;
    int map_installed;
    int map_state;
    long all_event_masks;
    long your_event_mask;
    long do_not_propagate_mask;
    int override_redirect;
    void *screen;
    unsigned char pad[64];
} LnvX11WindowAttributes_;

typedef struct LnvX11Api_ {
    LnvX11Atom_ (*intern_atom)(void *dpy, const char *name, int only_if_exists);
    char *(*get_atom_name)(void *dpy, LnvX11Atom_ atom);
    int (*free_mem)(void *data);
    int (*default_screen)(void *dpy);
    LnvX11Xid_ (*root_window)(void *dpy, int screen);
    LnvX11Xid_ (*create_window)(void *dpy, LnvX11Xid_ parent, int x, int y,
                                 unsigned int w, unsigned int h, unsigned int bw,
                                 int depth, unsigned int cls, void *visual,
                                 unsigned long valuemask, void *attrs);
    int (*destroy_window)(void *dpy, LnvX11Xid_ w);
    int (*select_input)(void *dpy, LnvX11Xid_ w, long event_mask);
    int (*set_selection_owner)(void *dpy, LnvX11Atom_ sel, LnvX11Xid_ owner, unsigned long time);
    LnvX11Xid_ (*get_selection_owner)(void *dpy, LnvX11Atom_ sel);
    int (*change_property)(void *dpy, LnvX11Xid_ w, LnvX11Atom_ prop, LnvX11Atom_ type,
                           int format, int mode, const unsigned char *data, int nelements);
    int (*get_window_property)(void *dpy, LnvX11Xid_ w, LnvX11Atom_ prop, long long_offset,
                               long long_length, int del, LnvX11Atom_ req_type,
                               LnvX11Atom_ *actual_type, int *actual_format,
                               unsigned long *nitems, unsigned long *bytes_after,
                               unsigned char **prop_return);
    int (*get_window_attributes)(void *dpy, LnvX11Xid_ w, LnvX11WindowAttributes_ *attr);
    int (*query_tree)(void *dpy, LnvX11Xid_ w, LnvX11Xid_ *root_ret, LnvX11Xid_ *parent_ret,
                      LnvX11Xid_ **children_ret, unsigned int *nchildren_ret);
    int (*translate_coords)(void *dpy, LnvX11Xid_ src_w, LnvX11Xid_ dst_w,
                            int src_x, int src_y, int *dst_x, int *dst_y, LnvX11Xid_ *child_ret);
    int (*send_event)(void *dpy, LnvX11Xid_ w, int propagate, long event_mask, LnvX11Event_ *ev);
    int (*flush)(void *dpy);
    int (*sync)(void *dpy, int discard);
    int (*grab_pointer)(void *dpy, LnvX11Xid_ grab_win, int owner_events, unsigned int event_mask,
                        int ptr_mode, int kbd_mode, LnvX11Xid_ confine_to, LnvX11Xid_ cursor,
                        unsigned long time);
    int (*ungrab_pointer)(void *dpy, unsigned long time);
    int (*grab_keyboard)(void *dpy, LnvX11Xid_ grab_win, int owner_events,
                         int ptr_mode, int kbd_mode, unsigned long time);
    int (*ungrab_keyboard)(void *dpy, unsigned long time);
    unsigned int (*keysym_to_keycode)(void *dpy, unsigned long keysym);
    LnvX11ErrorHandlerFn_ (*set_error_handler)(LnvX11ErrorHandlerFn_ handler);
    long (*max_request_size)(void *dpy);
    long (*extended_max_request_size)(void *dpy);
    int (*query_extension)(void *dpy, const char *name, int *major_opcode,
                           int *first_event, int *first_error);
} LnvX11Api_;

typedef struct LnvX11XiApi_ {
    bool loaded;
    int (*query_version)(void *dpy, int *major_inout, int *minor_inout);
    int (*get_client_pointer)(void *dpy, LnvX11Xid_ win, int *deviceid);
    LnvX11XIDeviceInfo_ *(*query_device)(void *dpy, int deviceid, int *ndevices_return);
    void (*free_device_info)(LnvX11XIDeviceInfo_ *info);
    int (*grab_device)(void *dpy, int deviceid, LnvX11Xid_ grab_win, unsigned long time,
                       unsigned long cursor, int grab_mode, int paired_device_mode,
                       int owner_events, LnvX11XIEventMask_ *mask);
    int (*ungrab_device)(void *dpy, int deviceid, unsigned long time);
} LnvX11XiApi_;

typedef struct LnvX11Atoms_ {
    bool initialized;
    LnvX11Atom_ xdnd_aware;
    LnvX11Atom_ xdnd_proxy;
    LnvX11Atom_ xdnd_enter;
    LnvX11Atom_ xdnd_position;
    LnvX11Atom_ xdnd_status;
    LnvX11Atom_ xdnd_leave;
    LnvX11Atom_ xdnd_drop;
    LnvX11Atom_ xdnd_finished;
    LnvX11Atom_ xdnd_type_list;
    LnvX11Atom_ xdnd_selection;
    LnvX11Atom_ action_copy;
    LnvX11Atom_ action_move;
    LnvX11Atom_ action_link;
    LnvX11Atom_ targets;
    LnvX11Atom_ incr;
} LnvX11Atoms_;

typedef struct LnvX11IncrTransfer_ {
    LnvX11Xid_ requestor;
    LnvX11Atom_ property;
    LnvX11Atom_ target;
    uint8_t *bytes;
    size_t len;
    size_t offset;
    size_t chunk_size;
    int64_t deadline_ns;
    struct LnvX11IncrTransfer_ *next;
} LnvX11IncrTransfer_;

typedef struct LnvX11AwareCacheEntry_ {
    bool valid;
    bool aware;
    LnvX11Xid_ win;
    LnvX11Xid_ proxy;
    long ver;
} LnvX11AwareCacheEntry_;

#define LNV_X11_MAX_PENDING_REQS_ 64u

typedef struct LnvX11PendingReq_ {
    LnvX11SelectionRequestEvent_ req;
    struct LnvX11PendingReq_ *next;
} LnvX11PendingReq_;

typedef struct LnvX11DragState_ {
    LnvPlatform *p;
    void *lib;
    void *lib_xi;
    LnvX11Api_ api;
    LnvX11XiApi_ xi;
    LnvX11Atoms_ atoms;
    void *dpy;
    int xi_opcode;
    bool xi2_probed;
    bool xi2_ready;
    LnvX11Xid_ owner_win;
    uint32_t wake_type;
    bool hook_installed;
    bool no_grab_for_test;
    /* Active drag session state (platform-thread only). */
    LnvDragShell_ *active_shell;
    LnvX11Xid_ src_win;
    unsigned int drag_button;
    LnvX11Xid_ cur_target;
    LnvX11Xid_ cur_target_proxy;
    long cur_target_ver;
    LnvX11Atom_ *type_atoms;
    uint32_t type_count;
    bool has_offer;
    bool has_session;
    bool offer_gave_files;
    bool dropped;
    bool drop_outside;
    bool drop_on_own;
    bool has_last_root;
    int last_root_x;
    int last_root_y;
    float drop_x_dip;
    float drop_y_dip;
    bool pending_drop_send;
    unsigned long pending_drop_time;
    LnvX11PendingReq_ *pending_reqs;
    LnvX11PendingReq_ *pending_reqs_tail;
    uint32_t pending_req_count;
    bool pointer_grabbed;
    bool keyboard_grabbed;
    bool xi_pointer_grabbed;
    bool xi_keyboard_grabbed;
    int xi_pointer_id;
    int xi_keyboard_id;
    bool waiting_status;
    bool target_accepted;
    bool has_pending_pos;
    int pending_root_x;
    int pending_root_y;
    unsigned long pending_time;
    bool waiting_finished;
    int64_t finish_deadline_ns;
    LnvDragAction accepted_action;
    unsigned int escape_keycode;
    /* In-flight ICCCM INCR transfers (independent malloc buffers; survive drag finish). */
    LnvX11IncrTransfer_ *incr_list;
    /* Per-drag XdndAware & short-TTL top-level tree cache to minimize X11 roundtrips. */
    LnvX11AwareCacheEntry_ aware_cache[LNV_X11_AWARE_CACHE_CAP_];
    uint32_t aware_cache_next;
    LnvX11Xid_ root_cached;
    LnvX11Xid_ *root_children;
    unsigned int root_nchildren;
    int64_t root_cache_expire_ns;
} LnvX11DragState_;

static bool lnv_x11_last_error_ = false;

static int lnv_x11_trap_handler_(void *dpy, LnvX11ErrorEvent_ *ev)
{
    LNV_UNUSED(dpy);
    LNV_UNUSED(ev);
    lnv_x11_last_error_ = true;
    return 0;
}

static bool lnv_x11_load_sym_(void *lib, const char *name, void *out_fn)
{
    void *sym = dlsym(lib, name);
    if (sym == NULL) return false;
    memcpy(out_fn, &sym, sizeof(sym));
    return true;
}

static bool lnv_x11_load_api_(void *lib, LnvX11Api_ *api)
{
    void *opt_ext;
    bool ok = lnv_x11_load_sym_(lib, "XInternAtom", &api->intern_atom) &&
              lnv_x11_load_sym_(lib, "XGetAtomName", &api->get_atom_name) &&
              lnv_x11_load_sym_(lib, "XFree", &api->free_mem) &&
              lnv_x11_load_sym_(lib, "XDefaultScreen", &api->default_screen) &&
              lnv_x11_load_sym_(lib, "XRootWindow", &api->root_window) &&
              lnv_x11_load_sym_(lib, "XCreateWindow", &api->create_window) &&
              lnv_x11_load_sym_(lib, "XDestroyWindow", &api->destroy_window) &&
              lnv_x11_load_sym_(lib, "XSelectInput", &api->select_input) &&
              lnv_x11_load_sym_(lib, "XSetSelectionOwner", &api->set_selection_owner) &&
              lnv_x11_load_sym_(lib, "XGetSelectionOwner", &api->get_selection_owner) &&
              lnv_x11_load_sym_(lib, "XChangeProperty", &api->change_property) &&
              lnv_x11_load_sym_(lib, "XGetWindowProperty", &api->get_window_property) &&
              lnv_x11_load_sym_(lib, "XGetWindowAttributes", &api->get_window_attributes) &&
              lnv_x11_load_sym_(lib, "XQueryTree", &api->query_tree) &&
              lnv_x11_load_sym_(lib, "XTranslateCoordinates", &api->translate_coords) &&
              lnv_x11_load_sym_(lib, "XSendEvent", &api->send_event) &&
              lnv_x11_load_sym_(lib, "XFlush", &api->flush) &&
              lnv_x11_load_sym_(lib, "XSync", &api->sync) &&
              lnv_x11_load_sym_(lib, "XGrabPointer", &api->grab_pointer) &&
              lnv_x11_load_sym_(lib, "XUngrabPointer", &api->ungrab_pointer) &&
              lnv_x11_load_sym_(lib, "XGrabKeyboard", &api->grab_keyboard) &&
              lnv_x11_load_sym_(lib, "XUngrabKeyboard", &api->ungrab_keyboard) &&
              lnv_x11_load_sym_(lib, "XKeysymToKeycode", &api->keysym_to_keycode) &&
              lnv_x11_load_sym_(lib, "XSetErrorHandler", &api->set_error_handler) &&
              lnv_x11_load_sym_(lib, "XMaxRequestSize", &api->max_request_size);
    opt_ext = dlsym(lib, "XExtendedMaxRequestSize");
    if (opt_ext != NULL) memcpy(&api->extended_max_request_size, &opt_ext, sizeof(opt_ext));
    opt_ext = dlsym(lib, "XQueryExtension");
    if (opt_ext != NULL) memcpy(&api->query_extension, &opt_ext, sizeof(opt_ext));
    return ok;
}

static bool lnv_x11_ensure_xi2_(LnvX11DragState_ *st, void *dpy)
{
    int xi_ev = 0, xi_err = 0, opcode = 0;
    int maj = 2, min = 0;
    int ndevs = 0;
    LnvX11XIDeviceInfo_ *devs = NULL;
    LnvX11ErrorHandlerFn_ prev;
    if (st == NULL || dpy == NULL) return false;
    if (st->xi2_probed) return st->xi2_ready;
    st->xi2_probed = true;
    st->xi2_ready = false;
    if (st->api.query_extension == NULL) return false;
    if (st->api.query_extension(dpy, "XInputExtension", &opcode, &xi_ev, &xi_err) == 0 || opcode <= 0) {
        return false;
    }
    if (!st->xi.loaded) {
        st->lib_xi = dlopen("libXi.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (st->lib_xi == NULL) return false;
        if (!lnv_x11_load_sym_(st->lib_xi, "XIQueryVersion", &st->xi.query_version) ||
            !lnv_x11_load_sym_(st->lib_xi, "XIGetClientPointer", &st->xi.get_client_pointer) ||
            !lnv_x11_load_sym_(st->lib_xi, "XIQueryDevice", &st->xi.query_device) ||
            !lnv_x11_load_sym_(st->lib_xi, "XIFreeDeviceInfo", &st->xi.free_device_info) ||
            !lnv_x11_load_sym_(st->lib_xi, "XIGrabDevice", &st->xi.grab_device) ||
            !lnv_x11_load_sym_(st->lib_xi, "XIUngrabDevice", &st->xi.ungrab_device)) {
            return false;
        }
        st->xi.loaded = true;
    }
    /* First probe with XIQueryDevice so we never trigger BadValue by re-calling XIQueryVersion
     * with a lower minor version than SDL3 already negotiated on this Display connection. */
    lnv_x11_last_error_ = false;
    prev = st->api.set_error_handler(lnv_x11_trap_handler_);
    devs = st->xi.query_device(dpy, LNV_XI_ALL_MASTER_DEVICES_, &ndevs);
    (void)st->api.sync(dpy, 0);
    if (devs != NULL && ndevs > 0 && !lnv_x11_last_error_) {
        st->xi.free_device_info(devs);
        (void)st->api.set_error_handler(prev);
        st->xi_opcode = opcode;
        st->xi2_ready = true;
        return true;
    }
    if (devs != NULL) st->xi.free_device_info(devs);
    lnv_x11_last_error_ = false;
    if (st->xi.query_version(dpy, &maj, &min) != 0 || lnv_x11_last_error_ || maj < 2) {
        (void)st->api.sync(dpy, 0);
        (void)st->api.set_error_handler(prev);
        return false;
    }
    (void)st->api.sync(dpy, 0);
    (void)st->api.set_error_handler(prev);
    st->xi_opcode = opcode;
    st->xi2_ready = true;
    return true;
}

static bool lnv_x11_find_xi2_master_pair_(LnvX11DragState_ *st, void *dpy, LnvX11Xid_ xwin,
                                          int *out_ptr_id, int *out_kbd_id)
{
    int ptr_id = 0, kbd_id = 0;
    int ndevs = 0, i;
    LnvX11XIDeviceInfo_ *devs = NULL;
    *out_ptr_id = 0;
    *out_kbd_id = 0;
    if (st->xi.get_client_pointer(dpy, xwin, &ptr_id) == 0 || ptr_id <= 0) {
        devs = st->xi.query_device(dpy, LNV_XI_ALL_MASTER_DEVICES_, &ndevs);
        if (devs != NULL) {
            for (i = 0; i < ndevs; ++i) {
                if (devs[i].use == LNV_XI_MASTER_POINTER_) {
                    ptr_id = devs[i].deviceid;
                    kbd_id = devs[i].attachment;
                    break;
                }
            }
            st->xi.free_device_info(devs);
        }
    } else {
        devs = st->xi.query_device(dpy, ptr_id, &ndevs);
        if (devs != NULL) {
            if (ndevs >= 1 && devs[0].use == LNV_XI_MASTER_POINTER_) {
                kbd_id = devs[0].attachment;
            }
            st->xi.free_device_info(devs);
        }
    }
    if (ptr_id <= 0) return false;
    *out_ptr_id = ptr_id;
    *out_kbd_id = (kbd_id > 0) ? kbd_id : 0;
    return true;
}

static void lnv_x11_invalidate_tree_cache_(LnvX11DragState_ *st)
{
    free(st->root_children);
    st->root_children = NULL;
    st->root_nchildren = 0u;
    st->root_cached = 0ul;
    st->root_cache_expire_ns = 0;
}

static void lnv_x11_clear_caches_(LnvX11DragState_ *st)
{
    memset(st->aware_cache, 0, sizeof(st->aware_cache));
    st->aware_cache_next = 0u;
    lnv_x11_invalidate_tree_cache_(st);
}

static void lnv_x11_invalidate_aware_win_(LnvX11DragState_ *st, LnvX11Xid_ win)
{
    uint32_t i;
    for (i = 0u; i < LNV_X11_AWARE_CACHE_CAP_; ++i) {
        if (st->aware_cache[i].valid &&
            (st->aware_cache[i].win == win || st->aware_cache[i].proxy == win)) {
            st->aware_cache[i].valid = false;
        }
    }
}

static void lnv_x11_free_incr_node_(LnvX11IncrTransfer_ *tx)
{
    if (tx == NULL) return;
    free(tx->bytes);
    free(tx);
}

static void lnv_x11_free_all_incr_(LnvX11DragState_ *st)
{
    LnvX11IncrTransfer_ *cur = st->incr_list;
    st->incr_list = NULL;
    while (cur != NULL) {
        LnvX11IncrTransfer_ *next = cur->next;
        lnv_x11_free_incr_node_(cur);
        cur = next;
    }
}

static bool lnv_x11_ensure_ready_(LnvX11DragState_ *st, void *dpy)
{
    LnvX11Xid_ root;
    LnvX11ErrorHandlerFn_ prev;
    if (st == NULL || dpy == NULL) return false;
    if (st->dpy == dpy && st->atoms.initialized && st->owner_win != 0ul) return true;
    st->dpy = dpy;
    if (!st->atoms.initialized) {
        st->atoms.xdnd_aware = st->api.intern_atom(dpy, "XdndAware", 0);
        st->atoms.xdnd_proxy = st->api.intern_atom(dpy, "XdndProxy", 0);
        st->atoms.xdnd_enter = st->api.intern_atom(dpy, "XdndEnter", 0);
        st->atoms.xdnd_position = st->api.intern_atom(dpy, "XdndPosition", 0);
        st->atoms.xdnd_status = st->api.intern_atom(dpy, "XdndStatus", 0);
        st->atoms.xdnd_leave = st->api.intern_atom(dpy, "XdndLeave", 0);
        st->atoms.xdnd_drop = st->api.intern_atom(dpy, "XdndDrop", 0);
        st->atoms.xdnd_finished = st->api.intern_atom(dpy, "XdndFinished", 0);
        st->atoms.xdnd_type_list = st->api.intern_atom(dpy, "XdndTypeList", 0);
        st->atoms.xdnd_selection = st->api.intern_atom(dpy, "XdndSelection", 0);
        st->atoms.action_copy = st->api.intern_atom(dpy, "XdndActionCopy", 0);
        st->atoms.action_move = st->api.intern_atom(dpy, "XdndActionMove", 0);
        st->atoms.action_link = st->api.intern_atom(dpy, "XdndActionLink", 0);
        st->atoms.targets = st->api.intern_atom(dpy, "TARGETS", 0);
        st->atoms.incr = st->api.intern_atom(dpy, "INCR", 0);
        st->escape_keycode = st->api.keysym_to_keycode(dpy, LNV_X11_XK_ESCAPE_);
        st->atoms.initialized = (st->atoms.xdnd_aware != 0ul && st->atoms.xdnd_enter != 0ul &&
                                 st->atoms.xdnd_position != 0ul && st->atoms.xdnd_status != 0ul &&
                                 st->atoms.xdnd_leave != 0ul && st->atoms.xdnd_drop != 0ul &&
                                 st->atoms.xdnd_finished != 0ul && st->atoms.xdnd_selection != 0ul &&
                                 st->atoms.xdnd_type_list != 0ul && st->atoms.targets != 0ul &&
                                 st->atoms.incr != 0ul);
        if (!st->atoms.initialized) return false;
    }
    if (st->owner_win == 0ul) {
        lnv_x11_last_error_ = false;
        prev = st->api.set_error_handler(lnv_x11_trap_handler_);
        root = st->api.root_window(dpy, st->api.default_screen(dpy));
        st->owner_win = st->api.create_window(dpy, root, -100, -100, 1u, 1u, 0u,
                                              0, LNV_X11_INPUT_ONLY_, NULL, 0ul, NULL);
        (void)st->api.sync(dpy, 0);
        (void)st->api.set_error_handler(prev);
        if (lnv_x11_last_error_ || st->owner_win == 0ul) {
            st->owner_win = 0ul;
            return false;
        }
    }
    return true;
}

static LnvX11Atom_ lnv_x11_action_to_atom_(const LnvX11DragState_ *st, LnvDragAction action)
{
    if (action == LNV_DRAG_ACTION_MOVE) return st->atoms.action_move;
    if (action == LNV_DRAG_ACTION_LINK) return st->atoms.action_link;
    if (action == LNV_DRAG_ACTION_COPY) return st->atoms.action_copy;
    return 0ul;
}

static LnvDragAction lnv_x11_atom_to_action_(const LnvX11DragState_ *st, LnvX11Atom_ atom)
{
    if (atom == 0ul) return LNV_DRAG_ACTION_NONE;
    if (atom == st->atoms.action_move) return LNV_DRAG_ACTION_MOVE;
    if (atom == st->atoms.action_link) return LNV_DRAG_ACTION_LINK;
    if (atom == st->atoms.action_copy) return LNV_DRAG_ACTION_COPY;
    return LNV_DRAG_ACTION_NONE;
}

static LnvX11Atom_ lnv_x11_preferred_action_atom_(LnvX11DragState_ *st)
{
    LnvDragAction allowed = lnv_drag_shell_allowed_actions_(st->active_shell);
    return lnv_x11_action_to_atom_(st, lnv_drag_xdnd_choose_action_(allowed, LNV_DRAG_ACTION_COPY));
}

/* Per XDND proxy rules: xclient.window is always the original target window, while XSendEvent
 * delivers the ClientMessage to send_dst (proxy window when XdndProxy is active). */
static void lnv_x11_send_client_msg_(LnvX11DragState_ *st, LnvX11Xid_ send_dst, LnvX11Xid_ msg_win,
                                     LnvX11Atom_ msg_type, long l0, long l1, long l2, long l3, long l4)
{
    LnvX11Event_ ev;
    LnvX11ErrorHandlerFn_ prev;
    if (st == NULL || st->dpy == NULL || send_dst == 0ul || msg_win == 0ul) return;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type = LNV_X11_CLIENT_MESSAGE_;
    ev.xclient.display = st->dpy;
    ev.xclient.window = msg_win;
    ev.xclient.message_type = msg_type;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = l0;
    ev.xclient.data.l[1] = l1;
    ev.xclient.data.l[2] = l2;
    ev.xclient.data.l[3] = l3;
    ev.xclient.data.l[4] = l4;
    lnv_x11_last_error_ = false;
    prev = st->api.set_error_handler(lnv_x11_trap_handler_);
    (void)st->api.send_event(st->dpy, send_dst, 0, LNV_X11_NO_EVENT_MASK_, &ev);
    (void)st->api.sync(st->dpy, 0);
    (void)st->api.set_error_handler(prev);
}

static bool lnv_x11_query_xdnd_aware_(LnvX11DragState_ *st, LnvX11Xid_ win,
                                      long *out_ver, LnvX11Xid_ *out_proxy)
{
    LnvX11Atom_ actual_type = 0ul;
    int actual_fmt = 0;
    unsigned long nitems = 0ul, bytes_after = 0ul;
    unsigned char *prop = NULL;
    LnvX11Xid_ target = win;
    LnvX11ErrorHandlerFn_ prev;
    long ver = 0;
    uint32_t ci;
    bool aware;

    *out_ver = 0;
    *out_proxy = win;
    if (win == 0ul || win == st->owner_win) return false;

    for (ci = 0u; ci < LNV_X11_AWARE_CACHE_CAP_; ++ci) {
        if (st->aware_cache[ci].valid && st->aware_cache[ci].win == win) {
            if (!st->aware_cache[ci].aware) return false;
            *out_ver = st->aware_cache[ci].ver;
            *out_proxy = st->aware_cache[ci].proxy;
            return true;
        }
    }

    lnv_x11_last_error_ = false;
    prev = st->api.set_error_handler(lnv_x11_trap_handler_);

    /* Follow reciprocal XdndProxy if present. */
    if (st->api.get_window_property(st->dpy, win, st->atoms.xdnd_proxy, 0L, 1L, 0,
                                    LNV_X11_XA_WINDOW_, &actual_type, &actual_fmt,
                                    &nitems, &bytes_after, &prop) == 0 &&
        prop != NULL && actual_type == LNV_X11_XA_WINDOW_ && actual_fmt == 32 && nitems >= 1ul) {
        LnvX11Xid_ candidate = *(const LnvX11Xid_ *)(const void *)prop;
        st->api.free_mem(prop);
        prop = NULL;
        if (candidate != 0ul && candidate != st->owner_win) {
            unsigned char *back_prop = NULL;
            actual_type = 0ul;
            actual_fmt = 0;
            nitems = 0ul;
            if (st->api.get_window_property(st->dpy, candidate, st->atoms.xdnd_proxy, 0L, 1L, 0,
                                            LNV_X11_XA_WINDOW_, &actual_type, &actual_fmt,
                                            &nitems, &bytes_after, &back_prop) == 0 &&
                back_prop != NULL && actual_type == LNV_X11_XA_WINDOW_ &&
                actual_fmt == 32 && nitems >= 1ul &&
                *(const LnvX11Xid_ *)(const void *)back_prop == candidate) {
                target = candidate;
            }
            if (back_prop != NULL) st->api.free_mem(back_prop);
        }
    } else if (prop != NULL) {
        st->api.free_mem(prop);
        prop = NULL;
    }

    actual_type = 0ul;
    actual_fmt = 0;
    nitems = 0ul;
    if (st->api.get_window_property(st->dpy, target, st->atoms.xdnd_aware, 0L, 1L, 0,
                                    LNV_X11_ANY_PROP_TYPE_, &actual_type, &actual_fmt,
                                    &nitems, &bytes_after, &prop) == 0 &&
        prop != NULL && actual_fmt == 32 && nitems >= 1ul) {
        ver = *(const long *)(const void *)prop;
    }
    if (prop != NULL) {
        st->api.free_mem(prop);
        prop = NULL;
    }
    if (ver < 3L && target != win) {
        actual_type = 0ul;
        actual_fmt = 0;
        nitems = 0ul;
        if (st->api.get_window_property(st->dpy, win, st->atoms.xdnd_aware, 0L, 1L, 0,
                                        LNV_X11_ANY_PROP_TYPE_, &actual_type, &actual_fmt,
                                        &nitems, &bytes_after, &prop) == 0 &&
            prop != NULL && actual_fmt == 32 && nitems >= 1ul) {
            ver = *(const long *)(const void *)prop;
        }
        if (prop != NULL) {
            st->api.free_mem(prop);
            prop = NULL;
        }
    }

    (void)st->api.sync(st->dpy, 0);
    (void)st->api.set_error_handler(prev);

    aware = (!lnv_x11_last_error_ && ver >= 3L);
    ci = st->aware_cache_next % LNV_X11_AWARE_CACHE_CAP_;
    st->aware_cache_next = (ci + 1u) % LNV_X11_AWARE_CACHE_CAP_;
    st->aware_cache[ci].valid = true;
    st->aware_cache[ci].aware = aware;
    st->aware_cache[ci].win = win;
    st->aware_cache[ci].proxy = target;
    st->aware_cache[ci].ver = (ver > LNV_X11_XDND_VERSION_) ? LNV_X11_XDND_VERSION_ : ver;

    if (!aware) return false;
    *out_ver = st->aware_cache[ci].ver;
    *out_proxy = target;
    return true;
}

static LnvX11Xid_ lnv_x11_find_target_at_(LnvX11DragState_ *st, int root_x, int root_y,
                                          long *out_ver, LnvX11Xid_ *out_proxy)
{
    LnvX11Xid_ root = st->api.root_window(st->dpy, st->api.default_screen(st->dpy));
    LnvX11Xid_ cur = root;
    LnvX11Xid_ found = 0ul;
    long found_ver = 0;
    LnvX11Xid_ found_proxy = 0ul;
    int64_t now = lnv_time_now_ns();
    int depth;

    *out_ver = 0;
    *out_proxy = 0ul;

    for (depth = 0; depth < LNV_X11_MAX_HIT_DEPTH_ && cur != 0ul; ++depth) {
        LnvX11Xid_ root_ret = root, parent_ret = 0ul;
        LnvX11Xid_ *children = NULL;
        LnvX11Xid_ *xfree_children = NULL;
        unsigned int nchildren = 0u;
        LnvX11Xid_ hit_child = 0ul;
        LnvX11ErrorHandlerFn_ prev;
        int i;
        long ver = 0;
        LnvX11Xid_ proxy = 0ul;

        if (cur != root && lnv_x11_query_xdnd_aware_(st, cur, &ver, &proxy)) {
            found = cur;
            found_ver = ver;
            found_proxy = proxy;
        }

        if (cur == root && st->root_cached == root && now < st->root_cache_expire_ns &&
            st->root_children != NULL) {
            children = st->root_children;
            nchildren = st->root_nchildren;
        } else {
            lnv_x11_last_error_ = false;
            prev = st->api.set_error_handler(lnv_x11_trap_handler_);
            if (st->api.query_tree(st->dpy, cur, &root_ret, &parent_ret,
                                   &xfree_children, &nchildren) == 0 || lnv_x11_last_error_) {
                if (xfree_children != NULL) st->api.free_mem(xfree_children);
                (void)st->api.sync(st->dpy, 0);
                (void)st->api.set_error_handler(prev);
                break;
            }
            (void)st->api.sync(st->dpy, 0);
            (void)st->api.set_error_handler(prev);
            children = xfree_children;
            if (cur == root) {
                lnv_x11_invalidate_tree_cache_(st);
                if (nchildren > 0u) {
                    LnvX11Xid_ *copy = (LnvX11Xid_ *)malloc((size_t)nchildren * sizeof(LnvX11Xid_));
                    if (copy != NULL) {
                        memcpy(copy, xfree_children, (size_t)nchildren * sizeof(LnvX11Xid_));
                        st->root_children = copy;
                        st->root_nchildren = nchildren;
                        st->root_cached = root;
                        st->root_cache_expire_ns = now + LNV_X11_TREE_CACHE_TTL_NS_;
                    }
                }
            }
        }

        {
            bool tree_dirty = false;
            prev = st->api.set_error_handler(lnv_x11_trap_handler_);
            for (i = (int)nchildren - 1; i >= 0; --i) {
                LnvX11Xid_ ch = children[i];
                LnvX11WindowAttributes_ attr;
                int tx = 0, ty = 0;
                LnvX11Xid_ dummy_child = 0ul;
                if (ch == st->owner_win || ch == 0ul) continue;
                /* Trap errors per child so one vanished window never aborts the entire walk. */
                lnv_x11_last_error_ = false;
                memset(&attr, 0, sizeof(attr));
                if (st->api.get_window_attributes(st->dpy, ch, &attr) == 0 || lnv_x11_last_error_) {
                    lnv_x11_invalidate_aware_win_(st, ch);
                    if (cur == root) tree_dirty = true;
                    continue;
                }
                if (attr.map_state != LNV_X11_IS_VIEWABLE_) {
                    continue;
                }
                lnv_x11_last_error_ = false;
                if (st->api.translate_coords(st->dpy, root_ret, ch, root_x, root_y,
                                             &tx, &ty, &dummy_child) != 0 && !lnv_x11_last_error_ &&
                    tx >= 0 && ty >= 0 && tx < attr.width && ty < attr.height) {
                    hit_child = ch;
                    break;
                }
            }
            (void)st->api.sync(st->dpy, 0);
            (void)st->api.set_error_handler(prev);
            if (tree_dirty) lnv_x11_invalidate_tree_cache_(st);
        }

        if (xfree_children != NULL) st->api.free_mem(xfree_children);
        if (hit_child == 0ul) break;
        cur = hit_child;
    }

    *out_ver = found_ver;
    *out_proxy = found_proxy;
    return found;
}

static LnvX11Xid_ lnv_x11_toplevel_of_(const LnvX11DragState_ *st, void *dpy, LnvX11Xid_ root, LnvX11Xid_ win)
{
    LnvX11Xid_ cur = win;
    int hop;
    if (st == NULL || dpy == NULL || win == 0ul || win == root) return win;
    for (hop = 0; hop < 16; ++hop) {
        LnvX11Xid_ r_ret = 0ul, parent = 0ul;
        LnvX11Xid_ *children = NULL;
        unsigned int nch = 0u;
        LnvX11ErrorHandlerFn_ prev;
        lnv_x11_last_error_ = false;
        prev = st->api.set_error_handler(lnv_x11_trap_handler_);
        if (st->api.query_tree(dpy, cur, &r_ret, &parent, &children, &nch) == 0 || lnv_x11_last_error_) {
            if (children != NULL) st->api.free_mem(children);
            (void)st->api.sync(dpy, 0);
            (void)st->api.set_error_handler(prev);
            break;
        }
        if (children != NULL) st->api.free_mem(children);
        (void)st->api.sync(dpy, 0);
        (void)st->api.set_error_handler(prev);
        if (parent == 0ul || parent == root || parent == cur) break;
        cur = parent;
    }
    return cur;
}

static LnvX11Xid_ lnv_x11_top_child_at_(const LnvX11DragState_ *st, void *dpy, LnvX11Xid_ root,
                                        int root_x, int root_y)
{
    LnvX11Xid_ r_ret = root, p_ret = 0ul;
    LnvX11Xid_ *children = NULL;
    unsigned int nch = 0u;
    LnvX11Xid_ hit = 0ul;
    LnvX11ErrorHandlerFn_ prev;
    int i;

    if (st == NULL || dpy == NULL || root == 0ul) return 0ul;
    lnv_x11_last_error_ = false;
    prev = st->api.set_error_handler(lnv_x11_trap_handler_);
    if (st->api.query_tree(dpy, root, &r_ret, &p_ret, &children, &nch) == 0 || lnv_x11_last_error_) {
        if (children != NULL) st->api.free_mem(children);
        (void)st->api.sync(dpy, 0);
        (void)st->api.set_error_handler(prev);
        return 0ul;
    }
    for (i = (int)nch - 1; i >= 0; --i) {
        LnvX11Xid_ ch = children[i];
        LnvX11WindowAttributes_ attr;
        int tx = 0, ty = 0;
        LnvX11Xid_ dummy = 0ul;
        if (ch == 0ul || ch == st->owner_win) continue;
        lnv_x11_last_error_ = false;
        memset(&attr, 0, sizeof(attr));
        if (st->api.get_window_attributes(dpy, ch, &attr) == 0 || lnv_x11_last_error_ ||
            attr.map_state != LNV_X11_IS_VIEWABLE_) {
            continue;
        }
        lnv_x11_last_error_ = false;
        if (st->api.translate_coords(dpy, root, ch, root_x, root_y, &tx, &ty, &dummy) != 0 &&
            !lnv_x11_last_error_ && tx >= 0 && ty >= 0 && tx < attr.width && ty < attr.height) {
            hit = ch;
            break;
        }
    }
    if (children != NULL) st->api.free_mem(children);
    (void)st->api.sync(dpy, 0);
    (void)st->api.set_error_handler(prev);
    return hit;
}

static bool lnv_x11_is_own_top_(const LnvX11DragState_ *st, void *dpy, LnvX11Xid_ root, LnvX11Xid_ top)
{
    const LnvPlatformWindow *w;
    if (st == NULL || st->p == NULL || top == 0ul) return false;
    for (w = st->p->windows; w != NULL; w = w->next) {
        LnvX11Xid_ ow;
        if (w->deferred_destroy || w->native_lost || w->surface.window_id == 0ull) continue;
        ow = (LnvX11Xid_)w->surface.window_id;
        if (ow == top || lnv_x11_toplevel_of_(st, dpy, root, ow) == top) return true;
    }
    return false;
}

static bool lnv_x11_is_own_win_(const LnvPlatform *p, LnvX11Xid_ win)
{
    const LnvPlatformWindow *w;
    if (p == NULL || win == 0ul) return false;
    for (w = p->windows; w != NULL; w = w->next) {
        if (!w->deferred_destroy && !w->native_lost && (LnvX11Xid_)w->surface.window_id == win) return true;
    }
    return false;
}

bool lnv_x11_window_covered_(const LnvPlatformWindow *w, LnvVec2 at, bool *out_ours)
{
    const char *drv;
    const LnvX11DragState_ *st;
    SDL_Window *sdlWin;
    void *dpy;
    LnvX11Xid_ xwin, root, hit, own_top, dummy = 0ul;
    float scale;
    int px, py, rx = 0, ry = 0;
    LnvX11ErrorHandlerFn_ prev;

    *out_ours = false;
    if (w == NULL || w->platform == NULL || !isfinite(at.x) || !isfinite(at.y)) return false;
    drv = SDL_GetCurrentVideoDriver();
    if (drv == NULL || strcmp(drv, "x11") != 0) return false;
    st = (const LnvX11DragState_ *)lnv_sdl_drag_state_for_test_(w->platform);
    if (st == NULL || st->lib == NULL) return false;
    sdlWin = (SDL_Window *)lnv_sdl_window_handle_(w);
    if (sdlWin == NULL) return false;
    dpy = SDL_GetPointerProperty(SDL_GetWindowProperties(sdlWin), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    xwin = (LnvX11Xid_)w->surface.window_id;
    if (dpy == NULL || xwin == 0ul) return false;
    root = st->api.root_window(dpy, st->api.default_screen(dpy));
    scale = (w->scale > 0.0f && isfinite(w->scale)) ? w->scale : 1.0f;
    px = (int)floor((double)at.x * (double)scale);
    py = (int)floor((double)at.y * (double)scale);
    lnv_x11_last_error_ = false;
    prev = st->api.set_error_handler(lnv_x11_trap_handler_);
    if (st->api.translate_coords(dpy, xwin, root, px, py, &rx, &ry, &dummy) == 0 || lnv_x11_last_error_) {
        (void)st->api.sync(dpy, 0);
        (void)st->api.set_error_handler(prev);
        return false;
    }
    (void)st->api.sync(dpy, 0);
    (void)st->api.set_error_handler(prev);
    hit = lnv_x11_top_child_at_(st, dpy, root, rx, ry);
    if (hit == 0ul) return false;
    own_top = lnv_x11_toplevel_of_(st, dpy, root, xwin);
    if (hit == own_top) {
        *out_ours = true;
        return false;
    }
    *out_ours = lnv_x11_is_own_top_(st, dpy, root, hit);
    return true;
}

static void lnv_x11_ungrab_(LnvX11DragState_ *st)
{
    if (st->dpy == NULL) return;
    if (st->xi_keyboard_grabbed) {
        (void)st->xi.ungrab_device(st->dpy, st->xi_keyboard_id, LNV_X11_CURRENT_TIME_);
        st->xi_keyboard_grabbed = false;
        st->xi_keyboard_id = 0;
    }
    if (st->xi_pointer_grabbed) {
        (void)st->xi.ungrab_device(st->dpy, st->xi_pointer_id, LNV_X11_CURRENT_TIME_);
        st->xi_pointer_grabbed = false;
        st->xi_pointer_id = 0;
    }
    if (st->keyboard_grabbed) {
        (void)st->api.ungrab_keyboard(st->dpy, LNV_X11_CURRENT_TIME_);
        st->keyboard_grabbed = false;
    }
    if (st->pointer_grabbed) {
        (void)st->api.ungrab_pointer(st->dpy, LNV_X11_CURRENT_TIME_);
        st->pointer_grabbed = false;
    }
}

static void lnv_x11_send_leave_(LnvX11DragState_ *st)
{
    if (st->cur_target != 0ul) {
        LnvX11Xid_ dst = (st->cur_target_proxy != 0ul) ? st->cur_target_proxy : st->cur_target;
        lnv_x11_send_client_msg_(st, dst, st->cur_target, st->atoms.xdnd_leave,
                                 (long)st->owner_win, 0L, 0L, 0L, 0L);
        st->cur_target = 0ul;
        st->cur_target_proxy = 0ul;
        st->cur_target_ver = 0L;
    }
    st->target_accepted = false;
    st->waiting_status = false;
    st->has_pending_pos = false;
    st->accepted_action = LNV_DRAG_ACTION_NONE;
}

static void lnv_x11_send_position_(LnvX11DragState_ *st, int root_x, int root_y, unsigned long ev_time)
{
    LnvX11Xid_ dst;
    long packed_xy;
    LnvX11Atom_ act_atom;
    if (st->cur_target == 0ul) return;
    dst = (st->cur_target_proxy != 0ul) ? st->cur_target_proxy : st->cur_target;
    packed_xy = (long)(((unsigned long)(uint16_t)root_x << 16u) | (unsigned long)(uint16_t)root_y);
    act_atom = lnv_x11_preferred_action_atom_(st);
    lnv_x11_send_client_msg_(st, dst, st->cur_target, st->atoms.xdnd_position,
                             (long)st->owner_win, 0L, packed_xy, (long)ev_time, (long)act_atom);
    st->waiting_status = true;
}

static void lnv_x11_clear_pending_reqs_(LnvX11DragState_ *st, bool send_refusal)
{
    LnvX11PendingReq_ *cur = st->pending_reqs;
    st->pending_reqs = NULL;
    st->pending_reqs_tail = NULL;
    st->pending_req_count = 0u;
    while (cur != NULL) {
        LnvX11PendingReq_ *next = cur->next;
        if (send_refusal && st->dpy != NULL && cur->req.requestor != 0ul) {
            LnvX11Event_ reply;
            LnvX11ErrorHandlerFn_ prev;
            memset(&reply, 0, sizeof(reply));
            reply.xselection.type = LNV_X11_SELECTION_NOTIFY_;
            reply.xselection.display = st->dpy;
            reply.xselection.requestor = cur->req.requestor;
            reply.xselection.selection = cur->req.selection;
            reply.xselection.target = cur->req.target;
            reply.xselection.property = 0ul;
            reply.xselection.time = cur->req.time;
            lnv_x11_last_error_ = false;
            prev = st->api.set_error_handler(lnv_x11_trap_handler_);
            (void)st->api.send_event(st->dpy, cur->req.requestor, 0, LNV_X11_NO_EVENT_MASK_, &reply);
            (void)st->api.sync(st->dpy, 0);
            (void)st->api.set_error_handler(prev);
        }
        free(cur);
        cur = next;
    }
}

static void lnv_x11_clear_active_(LnvX11DragState_ *st, bool clear_selection_owner)
{
    lnv_x11_ungrab_(st);
    lnv_x11_clear_pending_reqs_(st, clear_selection_owner);
    if (clear_selection_owner && st->dpy != NULL && st->owner_win != 0ul && st->atoms.initialized) {
        if (st->api.get_selection_owner(st->dpy, st->atoms.xdnd_selection) == st->owner_win) {
            (void)st->api.set_selection_owner(st->dpy, st->atoms.xdnd_selection, 0ul, LNV_X11_CURRENT_TIME_);
            (void)st->api.flush(st->dpy);
        }
    }
    st->cur_target = 0ul;
    st->cur_target_proxy = 0ul;
    st->cur_target_ver = 0L;
    st->src_win = 0ul;
    st->drag_button = 0u;
    st->has_offer = false;
    st->has_session = false;
    st->offer_gave_files = false;
    st->dropped = false;
    st->drop_outside = false;
    st->drop_on_own = false;
    st->has_last_root = false;
    st->drop_x_dip = NAN;
    st->drop_y_dip = NAN;
    st->pending_drop_send = false;
    st->pending_drop_time = 0ul;
    st->waiting_status = false;
    st->target_accepted = false;
    st->has_pending_pos = false;
    st->waiting_finished = false;
    st->finish_deadline_ns = 0;
    st->accepted_action = LNV_DRAG_ACTION_NONE;
    lnv_x11_clear_caches_(st);
    free(st->type_atoms);
    st->type_atoms = NULL;
    st->type_count = 0u;
    if (st->active_shell != NULL) {
        lnv_drag_shell_unbind_(st->active_shell);
        lnv_drag_shell_release_(st->active_shell);
        st->active_shell = NULL;
    }
}

static void lnv_x11_push_wake_(const LnvX11DragState_ *st)
{
    if (st != NULL && st->wake_type != 0u) {
        SDL_Event wakeEv;
        SDL_zero(wakeEv);
        wakeEv.type = st->wake_type;
        (void)SDL_PushEvent(&wakeEv);
    }
}

static void lnv_x11_complete_now_(LnvX11DragState_ *st, LnvDragAction action, LnvResult res, bool accepted)
{
    uint32_t wake_type = 0u;
    if (st->active_shell == NULL) return;
    lnv_x11_ungrab_(st);
    if (lnv_drag_shell_set_pending_complete_(st->active_shell, action, res, accepted, &wake_type) &&
        wake_type != 0u) {
        lnv_x11_push_wake_(st);
    }
}

static void lnv_x11_handle_motion_(LnvX11DragState_ *st, int root_x, int root_y, unsigned long ev_time)
{
    long ver = 0;
    LnvX11Xid_ proxy = 0ul;
    LnvX11Xid_ target;
    if (st->active_shell == NULL || st->waiting_finished) return;
    st->last_root_x = root_x;
    st->last_root_y = root_y;
    st->has_last_root = true;

    target = lnv_x11_find_target_at_(st, root_x, root_y, &ver, &proxy);
    if (target != st->cur_target) {
        lnv_x11_send_leave_(st);
        st->cur_target = target;
        st->cur_target_proxy = proxy;
        st->cur_target_ver = ver;
        if (target != 0ul) {
            long flags = (ver << 24u) | (st->type_count > 3u ? 1L : 0L);
            long t0 = st->type_count > 0u ? (long)st->type_atoms[0] : 0L;
            long t1 = st->type_count > 1u ? (long)st->type_atoms[1] : 0L;
            long t2 = st->type_count > 2u ? (long)st->type_atoms[2] : 0L;
            lnv_x11_send_client_msg_(st, proxy, target, st->atoms.xdnd_enter,
                                     (long)st->owner_win, flags, t0, t1, t2);
        }
    }
    if (st->cur_target != 0ul) {
        if (st->waiting_status) {
            st->has_pending_pos = true;
            st->pending_root_x = root_x;
            st->pending_root_y = root_y;
            st->pending_time = ev_time;
        } else {
            lnv_x11_send_position_(st, root_x, root_y, ev_time);
        }
    }
}

static void lnv_x11_note_drop_place_(LnvX11DragState_ *st)
{
    LnvX11Xid_ root = (st->dpy != NULL) ? st->api.root_window(st->dpy, st->api.default_screen(st->dpy)) : 0ul;
    st->dropped = true;
    st->drop_x_dip = NAN;
    st->drop_y_dip = NAN;
    st->drop_on_own = false;
    st->drop_outside = true;

    if (st->cur_target != 0ul && st->p != NULL) {
        if (lnv_x11_is_own_win_(st->p, st->cur_target)) {
            st->drop_on_own = true;
            st->drop_outside = false;
        }
    } else if (st->has_last_root && st->dpy != NULL && root != 0ul) {
        LnvX11Xid_ hit = lnv_x11_top_child_at_(st, st->dpy, root, st->last_root_x, st->last_root_y);
        if (hit != 0ul && lnv_x11_is_own_top_(st, st->dpy, root, hit)) {
            st->drop_on_own = true;
            st->drop_outside = false;
        }
    }

    if (st->has_last_root && st->dpy != NULL && root != 0ul && st->p != NULL && st->src_win != 0ul) {
        const LnvPlatformWindow *src = lnv_platform_find_window_(st->p, st->p->active_drag_source_wid);
        if (src != NULL) {
            int lx = 0, ly = 0;
            LnvX11Xid_ dummy = 0ul;
            LnvX11ErrorHandlerFn_ prev;
            lnv_x11_last_error_ = false;
            prev = st->api.set_error_handler(lnv_x11_trap_handler_);
            if (st->api.translate_coords(st->dpy, root, st->src_win,
                                         st->last_root_x, st->last_root_y, &lx, &ly, &dummy) != 0 &&
                !lnv_x11_last_error_) {
                float scale = (src->scale > 0.0f && isfinite(src->scale)) ? src->scale : 1.0f;
                st->drop_x_dip = (float)lx / scale;
                st->drop_y_dip = (float)ly / scale;
            }
            (void)st->api.sync(st->dpy, 0);
            (void)st->api.set_error_handler(prev);
        }
    }
}

static void lnv_x11_handle_release_(LnvX11DragState_ *st, unsigned int button, unsigned long ev_time)
{
    if (st->active_shell == NULL || st->waiting_finished) return;
    /* Ignore scroll wheel releases (buttons 4..7) and unrelated mouse buttons. */
    if (button >= 4u && button <= 7u) return;
    if (st->drag_button != 0u && button != st->drag_button) return;

    lnv_x11_ungrab_(st);
    lnv_x11_note_drop_place_(st);
    if (st->cur_target != 0ul && st->target_accepted && st->accepted_action != LNV_DRAG_ACTION_NONE) {
        if (st->has_offer && st->offer_gave_files && !(st->drop_on_own && st->has_session)) {
            /* Defer XdndDrop to pump so offer->make_files runs on platform thread outside SDL_PollEvent. */
            st->pending_drop_send = true;
            st->pending_drop_time = ev_time;
            st->waiting_finished = true;
            st->finish_deadline_ns = lnv_time_now_ns() + LNV_X11_FINISH_TIMEOUT_NS_;
            lnv_x11_push_wake_(st);
        } else {
            LnvX11Xid_ dst = (st->cur_target_proxy != 0ul) ? st->cur_target_proxy : st->cur_target;
            lnv_x11_send_client_msg_(st, dst, st->cur_target, st->atoms.xdnd_drop,
                                     (long)st->owner_win, 0L, (long)ev_time, 0L, 0L);
            st->waiting_finished = true;
            st->finish_deadline_ns = lnv_time_now_ns() + LNV_X11_FINISH_TIMEOUT_NS_;
        }
    } else {
        lnv_x11_send_leave_(st);
        lnv_x11_complete_now_(st, LNV_DRAG_ACTION_NONE, LNV_OK, false);
    }
}

static size_t lnv_x11_max_prop_bytes_(const LnvX11DragState_ *st)
{
    long words = 0;
    if (st->api.extended_max_request_size != NULL) {
        words = st->api.extended_max_request_size(st->dpy);
    }
    if (words <= 0) words = st->api.max_request_size(st->dpy);
    if (words <= 64) return 262144u;
    /* Reserve 64 words for X11 ChangeProperty request header. */
    return (size_t)(words - 64) * 4u;
}

static size_t lnv_x11_incr_chunk_bytes_(const LnvX11DragState_ *st)
{
    size_t max_bytes = lnv_x11_max_prop_bytes_(st);
    return max_bytes < (size_t)LNV_X11_INCR_CHUNK_MAX_ ? max_bytes : (size_t)LNV_X11_INCR_CHUNK_MAX_;
}

static void lnv_x11_abort_incr_for_win_(LnvX11DragState_ *st, LnvX11Xid_ win)
{
    LnvX11IncrTransfer_ **pp = &st->incr_list;
    while (*pp != NULL) {
        if ((*pp)->requestor == win) {
            LnvX11IncrTransfer_ *dead = *pp;
            *pp = dead->next;
            lnv_x11_free_incr_node_(dead);
        } else {
            pp = &(*pp)->next;
        }
    }
}

static void lnv_x11_step_incr_(LnvX11DragState_ *st, LnvX11Xid_ win, LnvX11Atom_ prop)
{
    LnvX11IncrTransfer_ **pp = &st->incr_list;
    while (*pp != NULL) {
        LnvX11IncrTransfer_ *tx = *pp;
        if (tx->requestor == win && tx->property == prop) {
            size_t rem = tx->len - tx->offset;
            size_t n = rem > tx->chunk_size ? tx->chunk_size : rem;
            static const unsigned char empty_byte[1] = {0u};
            LnvX11ErrorHandlerFn_ prev;
            lnv_x11_last_error_ = false;
            prev = st->api.set_error_handler(lnv_x11_trap_handler_);
            (void)st->api.change_property(st->dpy, tx->requestor, tx->property, tx->target, 8,
                                          LNV_X11_PROP_MODE_REPLACE_,
                                          (n > 0u && tx->bytes != NULL) ? (tx->bytes + tx->offset) : empty_byte,
                                          (int)n);
            (void)st->api.sync(st->dpy, 0);
            (void)st->api.set_error_handler(prev);
            if (lnv_x11_last_error_ || n == 0u) {
                *pp = tx->next;
                lnv_x11_free_incr_node_(tx);
            } else {
                tx->offset += n;
                tx->deadline_ns = lnv_time_now_ns() + LNV_X11_INCR_TIMEOUT_NS_;
                if (st->waiting_finished) {
                    st->finish_deadline_ns = lnv_time_now_ns() + LNV_X11_FINISH_TIMEOUT_NS_;
                }
            }
            return;
        }
        pp = &(*pp)->next;
    }
}

static bool lnv_x11_start_incr_(LnvX11DragState_ *st, const LnvX11SelectionRequestEvent_ *req,
                                LnvX11Atom_ prop, uint8_t *bytes, size_t len, size_t chunk_size)
{
    LnvX11WindowAttributes_ attr;
    LnvX11ErrorHandlerFn_ prev;
    long size_hint = (len > (size_t)0x7FFFFFFFu) ? (long)0x7FFFFFFFu : (long)len;
    LnvX11IncrTransfer_ *tx;

    tx = (LnvX11IncrTransfer_ *)calloc(1u, sizeof(LnvX11IncrTransfer_));
    if (tx == NULL) return false;

    lnv_x11_last_error_ = false;
    prev = st->api.set_error_handler(lnv_x11_trap_handler_);
    memset(&attr, 0, sizeof(attr));
    if (st->api.get_window_attributes(st->dpy, req->requestor, &attr) != 0 && !lnv_x11_last_error_) {
        long want_mask = attr.your_event_mask | LNV_X11_PROP_CHANGE_MASK_ | LNV_X11_STRUCT_NOTIFY_MASK_;
        (void)st->api.select_input(st->dpy, req->requestor, want_mask);
    }
    if (!lnv_x11_last_error_) {
        (void)st->api.change_property(st->dpy, req->requestor, prop, st->atoms.incr, 32,
                                      LNV_X11_PROP_MODE_REPLACE_,
                                      (const unsigned char *)&size_hint, 1);
    }
    (void)st->api.sync(st->dpy, 0);
    (void)st->api.set_error_handler(prev);
    if (lnv_x11_last_error_) {
        free(tx);
        return false;
    }

    /* Replace any stale INCR transfer targeting the exact same (requestor, property). */
    {
        LnvX11IncrTransfer_ **pp = &st->incr_list;
        while (*pp != NULL) {
            if ((*pp)->requestor == req->requestor && (*pp)->property == prop) {
                LnvX11IncrTransfer_ *old = *pp;
                *pp = old->next;
                lnv_x11_free_incr_node_(old);
                break;
            }
            pp = &(*pp)->next;
        }
    }

    tx->requestor = req->requestor;
    tx->property = prop;
    tx->target = req->target;
    tx->bytes = bytes;
    tx->len = len;
    tx->offset = 0u;
    tx->chunk_size = chunk_size;
    tx->deadline_ns = lnv_time_now_ns() + LNV_X11_INCR_TIMEOUT_NS_;
    tx->next = st->incr_list;
    st->incr_list = tx;
    return true;
}

static void lnv_x11_reply_selection_bytes_(LnvX11DragState_ *st, const LnvX11SelectionRequestEvent_ *req,
                                           bool have_bytes, uint8_t *bytes, size_t len)
{
    LnvX11Event_ reply;
    LnvX11Atom_ prop = (req->property != 0ul) ? req->property : req->target;
    bool ok = false;
    LnvX11ErrorHandlerFn_ prev;

    memset(&reply, 0, sizeof(reply));
    reply.xselection.type = LNV_X11_SELECTION_NOTIFY_;
    reply.xselection.display = st->dpy;
    reply.xselection.requestor = req->requestor;
    reply.xselection.selection = req->selection;
    reply.xselection.target = req->target;
    reply.xselection.property = 0ul;
    reply.xselection.time = req->time;

    if (have_bytes && req->requestor != 0ul) {
        size_t chunk_size = lnv_x11_incr_chunk_bytes_(st);
        if (len > chunk_size) {
            if (lnv_x11_start_incr_(st, req, prop, bytes, len, chunk_size)) {
                bytes = NULL; /* ownership transferred to st->incr_list */
                ok = true;
            }
        } else {
            static const unsigned char empty_byte[1] = {0u};
            lnv_x11_last_error_ = false;
            prev = st->api.set_error_handler(lnv_x11_trap_handler_);
            (void)st->api.change_property(st->dpy, req->requestor, prop, req->target, 8,
                                          LNV_X11_PROP_MODE_REPLACE_,
                                          (len > 0u && bytes != NULL) ? bytes : empty_byte,
                                          (int)len);
            (void)st->api.sync(st->dpy, 0);
            (void)st->api.set_error_handler(prev);
            ok = !lnv_x11_last_error_;
        }
    }
    free(bytes);

    if (ok) reply.xselection.property = prop;
    lnv_x11_last_error_ = false;
    prev = st->api.set_error_handler(lnv_x11_trap_handler_);
    (void)st->api.send_event(st->dpy, req->requestor, 0, LNV_X11_NO_EVENT_MASK_, &reply);
    /* Must XSync (not XFlush) before restoring error handler so BadWindow is trapped safely. */
    (void)st->api.sync(st->dpy, 0);
    (void)st->api.set_error_handler(prev);
    if (lnv_x11_last_error_ && ok) {
        lnv_x11_abort_incr_for_win_(st, req->requestor);
    }
}

static void lnv_x11_handle_selection_request_(LnvX11DragState_ *st, const LnvX11SelectionRequestEvent_ *req)
{
    LnvX11Event_ reply;
    LnvX11Atom_ prop = (req->property != 0ul) ? req->property : req->target;
    bool ok = false;
    LnvX11ErrorHandlerFn_ prev;

    if (st->active_shell != NULL && req->requestor != 0ul && req->target != st->atoms.targets) {
        char *atom_name = NULL;
        lnv_x11_last_error_ = false;
        prev = st->api.set_error_handler(lnv_x11_trap_handler_);
        atom_name = st->api.get_atom_name(st->dpy, req->target);
        (void)st->api.sync(st->dpy, 0);
        (void)st->api.set_error_handler(prev);
        if (lnv_x11_last_error_) {
            if (atom_name != NULL) st->api.free_mem(atom_name);
            atom_name = NULL;
        }
        if (atom_name != NULL) {
            uint8_t *bytes = NULL;
            size_t len = 0u;
            if (lnv_drag_shell_copy_format_malloc_(st->active_shell, atom_name, &bytes, &len)) {
                st->api.free_mem(atom_name);
                lnv_x11_reply_selection_bytes_(st, req, true, bytes, len);
                return;
            }
            st->api.free_mem(atom_name);
            if (st->has_offer && st->pending_req_count < LNV_X11_MAX_PENDING_REQS_) {
                /* Defer offer->provide to lnv_x11_drag_pump_ (outside SDL_PollEvent). */
                LnvX11PendingReq_ *node = (LnvX11PendingReq_ *)calloc(1u, sizeof(LnvX11PendingReq_));
                if (node != NULL) {
                    node->req = *req;
                    if (st->pending_reqs_tail != NULL) st->pending_reqs_tail->next = node;
                    else st->pending_reqs = node;
                    st->pending_reqs_tail = node;
                    st->pending_req_count++;
                    lnv_x11_push_wake_(st);
                    return;
                }
            }
        }
        lnv_x11_reply_selection_bytes_(st, req, false, NULL, 0u);
        return;
    }

    memset(&reply, 0, sizeof(reply));
    reply.xselection.type = LNV_X11_SELECTION_NOTIFY_;
    reply.xselection.display = st->dpy;
    reply.xselection.requestor = req->requestor;
    reply.xselection.selection = req->selection;
    reply.xselection.target = req->target;
    reply.xselection.property = 0ul;
    reply.xselection.time = req->time;

    if (st->active_shell != NULL && req->requestor != 0ul && req->target == st->atoms.targets) {
        lnv_x11_last_error_ = false;
        prev = st->api.set_error_handler(lnv_x11_trap_handler_);
        (void)st->api.change_property(st->dpy, req->requestor, prop, LNV_X11_XA_ATOM_, 32,
                                      LNV_X11_PROP_MODE_REPLACE_,
                                      (const unsigned char *)st->type_atoms,
                                      (int)st->type_count);
        (void)st->api.sync(st->dpy, 0);
        (void)st->api.set_error_handler(prev);
        ok = !lnv_x11_last_error_;
    }

    if (ok) reply.xselection.property = prop;
    lnv_x11_last_error_ = false;
    prev = st->api.set_error_handler(lnv_x11_trap_handler_);
    (void)st->api.send_event(st->dpy, req->requestor, 0, LNV_X11_NO_EVENT_MASK_, &reply);
    (void)st->api.sync(st->dpy, 0);
    (void)st->api.set_error_handler(prev);
}

static bool lnv_x11_event_hook_(void *userdata, const void *xevent)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)userdata;
    const LnvX11Event_ *ev = (const LnvX11Event_ *)xevent;
    if (st == NULL || ev == NULL || !st->atoms.initialized) return true;

    /* Handle INCR progress & target destruction even after active_shell finishes. */
    if (ev->type == LNV_X11_PROPERTY_NOTIFY_) {
        if (st->incr_list != NULL && ev->xproperty.state == LNV_X11_PROP_DELETE_) {
            lnv_x11_step_incr_(st, ev->xproperty.window, ev->xproperty.atom);
        }
        if (ev->xproperty.atom == st->atoms.xdnd_aware || ev->xproperty.atom == st->atoms.xdnd_proxy) {
            lnv_x11_invalidate_aware_win_(st, ev->xproperty.window);
        }
        return true;
    }
    if (ev->type == LNV_X11_DESTROY_NOTIFY_) {
        lnv_x11_abort_incr_for_win_(st, ev->xdestroywindow.window);
        lnv_x11_invalidate_aware_win_(st, ev->xdestroywindow.window);
        lnv_x11_invalidate_tree_cache_(st);
        return true;
    }
    if (ev->type == LNV_X11_UNMAP_NOTIFY_ || ev->type == LNV_X11_MAP_NOTIFY_ ||
        ev->type == LNV_X11_CONFIGURE_NOTIFY_) {
        if (st->active_shell != NULL) lnv_x11_invalidate_tree_cache_(st);
        return true;
    }

    if (st->active_shell == NULL) return true;

    if (ev->type == LNV_X11_SELECTION_REQUEST_ &&
        ev->xselectionrequest.selection == st->atoms.xdnd_selection &&
        ev->xselectionrequest.owner == st->owner_win) {
        lnv_x11_handle_selection_request_(st, &ev->xselectionrequest);
        return false;
    }
    if (ev->type == LNV_X11_SELECTION_CLEAR_ &&
        ev->xselectionclear.selection == st->atoms.xdnd_selection &&
        ev->xselectionclear.window == st->owner_win) {
        /* Ignore stale SelectionClear from an earlier drag's release if we still own the selection. */
        if (st->api.get_selection_owner(st->dpy, st->atoms.xdnd_selection) != st->owner_win) {
            lnv_x11_complete_now_(st, LNV_DRAG_ACTION_NONE, LNV_OK, false);
        }
        return false;
    }
    if (ev->type == LNV_X11_CLIENT_MESSAGE_) {
        if (ev->xclient.message_type == st->atoms.xdnd_status) {
            if (st->cur_target != 0ul &&
                ((LnvX11Xid_)ev->xclient.data.l[0] == st->cur_target ||
                 (LnvX11Xid_)ev->xclient.data.l[0] == st->cur_target_proxy)) {
                bool raw_accepted = (ev->xclient.data.l[1] & 1L) != 0L;
                LnvDragAction allowed = lnv_drag_shell_allowed_actions_(st->active_shell);
                LnvDragAction act = lnv_x11_atom_to_action_(st, (LnvX11Atom_)ev->xclient.data.l[4]);
                if (!raw_accepted || (act & allowed) == 0u) {
                    st->target_accepted = false;
                    st->accepted_action = LNV_DRAG_ACTION_NONE;
                } else {
                    st->target_accepted = true;
                    st->accepted_action = act;
                }
                st->waiting_status = false;
                if (st->has_pending_pos && !st->waiting_finished) {
                    int rx = st->pending_root_x;
                    int ry = st->pending_root_y;
                    unsigned long tm = st->pending_time;
                    st->has_pending_pos = false;
                    lnv_x11_send_position_(st, rx, ry, tm);
                }
            }
            return false;
        }
        if (ev->xclient.message_type == st->atoms.xdnd_finished) {
            if (st->waiting_finished &&
                ((LnvX11Xid_)ev->xclient.data.l[0] == st->cur_target ||
                 (LnvX11Xid_)ev->xclient.data.l[0] == st->cur_target_proxy)) {
                LnvDragAction allowed = lnv_drag_shell_allowed_actions_(st->active_shell);
                bool ok = (st->cur_target_ver >= 5L) ? ((ev->xclient.data.l[1] & 1L) != 0L) : true;
                LnvDragAction final_act = lnv_x11_atom_to_action_(st, (LnvX11Atom_)ev->xclient.data.l[2]);
                if (ok && final_act == LNV_DRAG_ACTION_NONE) final_act = st->accepted_action;
                if (!ok || (final_act & allowed) == 0u) {
                    final_act = LNV_DRAG_ACTION_NONE;
                    ok = false;
                }
                lnv_x11_complete_now_(st, final_act, LNV_OK, ok);
            }
            return false;
        }
    }
    if (ev->type == LNV_X11_GENERIC_EVENT_) {
        if (st->xi2_ready && ev->xcookie.extension == st->xi_opcode && ev->xcookie.data != NULL) {
            const LnvX11XIDeviceEvent_ *xi_ev = (const LnvX11XIDeviceEvent_ *)ev->xcookie.data;
            if (xi_ev->evtype == LNV_XI_MOTION_) {
                lnv_x11_handle_motion_(st, (int)xi_ev->root_x, (int)xi_ev->root_y, xi_ev->time);
                return true; /* let SDL keep cursor state consistent */
            }
            if (xi_ev->evtype == LNV_XI_BUTTON_RELEASE_) {
                st->last_root_x = (int)xi_ev->root_x;
                st->last_root_y = (int)xi_ev->root_y;
                st->has_last_root = true;
                lnv_x11_handle_release_(st, (unsigned int)xi_ev->detail, xi_ev->time);
                return true; /* let SDL release its pressed button tracking */
            }
            if (xi_ev->evtype == LNV_XI_KEY_PRESS_ && st->escape_keycode != 0u &&
                (unsigned int)xi_ev->detail == st->escape_keycode && !st->waiting_finished) {
                lnv_x11_send_leave_(st);
                lnv_x11_complete_now_(st, LNV_DRAG_ACTION_NONE, LNV_OK, false);
                return false;
            }
        }
        return true;
    }
    if (ev->type == LNV_X11_MOTION_NOTIFY_) {
        lnv_x11_handle_motion_(st, ev->xmotion.x_root, ev->xmotion.y_root, ev->xmotion.time);
        return true; /* let SDL keep cursor state consistent */
    }
    if (ev->type == LNV_X11_BUTTON_RELEASE_) {
        st->last_root_x = ev->xbutton.x_root;
        st->last_root_y = ev->xbutton.y_root;
        st->has_last_root = true;
        lnv_x11_handle_release_(st, ev->xbutton.button, ev->xbutton.time);
        return true; /* let SDL release its pressed button tracking */
    }
    if (ev->type == LNV_X11_KEY_PRESS_ && st->escape_keycode != 0u &&
        ev->xkey.keycode == st->escape_keycode && !st->waiting_finished) {
        lnv_x11_send_leave_(st);
        lnv_x11_complete_now_(st, LNV_DRAG_ACTION_NONE, LNV_OK, false);
        return false;
    }
    return true;
}

static bool lnv_x11_append_atom_(LnvX11Atom_ **io_atoms, uint32_t *io_count, uint32_t *io_cap,
                                 LnvX11Atom_ atom)
{
    uint32_t i;
    if (atom == 0ul) return true;
    for (i = 0u; i < *io_count; ++i) {
        if ((*io_atoms)[i] == atom) return true;
    }
    if (*io_count == *io_cap) {
        uint32_t ncap = (*io_cap == 0u) ? 16u : (*io_cap * 2u);
        LnvX11Atom_ *nbuf = (LnvX11Atom_ *)realloc(*io_atoms, (size_t)ncap * sizeof(LnvX11Atom_));
        if (nbuf == NULL) return false;
        *io_atoms = nbuf;
        *io_cap = ncap;
    }
    (*io_atoms)[(*io_count)++] = atom;
    return true;
}

static bool lnv_x11_build_type_atoms_(LnvX11DragState_ *st, LnvDragShell_ *shell,
                                      LnvX11Atom_ **out_atoms, uint32_t *out_count)
{
    char *mimes = NULL;
    uint32_t mcount = 0u;
    LnvX11Atom_ *atoms = NULL;
    uint32_t count = 0u, cap = 0u;
    bool ok = true;
    uint32_t i;
    size_t off = 0u;

    *out_atoms = NULL;
    *out_count = 0u;
    if (!lnv_drag_shell_copy_mime_list_malloc_(shell, &mimes, &mcount) || mimes == NULL) {
        free(mimes);
        return false;
    }
    for (i = 0u; ok && i < mcount; ++i) {
        const char *m = mimes + off;
        off += strlen(m) + 1u;
        if (strcmp(m, "text/plain;charset=utf-8") == 0) {
            ok = ok && lnv_x11_append_atom_(&atoms, &count, &cap,
                                            st->api.intern_atom(st->dpy, "UTF8_STRING", 0));
            ok = ok && lnv_x11_append_atom_(&atoms, &count, &cap,
                                            st->api.intern_atom(st->dpy, "text/plain;charset=utf-8", 0));
            ok = ok && lnv_x11_append_atom_(&atoms, &count, &cap,
                                            st->api.intern_atom(st->dpy, "text/plain", 0));
            ok = ok && lnv_x11_append_atom_(&atoms, &count, &cap,
                                            st->api.intern_atom(st->dpy, "TEXT", 0));
            ok = ok && lnv_x11_append_atom_(&atoms, &count, &cap,
                                            st->api.intern_atom(st->dpy, "STRING", 0));
        } else {
            ok = ok && lnv_x11_append_atom_(&atoms, &count, &cap,
                                            st->api.intern_atom(st->dpy, m, 0));
        }
    }
    free(mimes);
    if (!ok || count == 0u) {
        free(atoms);
        return false;
    }
    *out_atoms = atoms;
    *out_count = count;
    return true;
}

void *lnv_x11_drag_init_(LnvPlatform *p, uint32_t wake_type)
{
    void *lib;
    LnvX11DragState_ *st;
    if (p == NULL) return NULL;
    lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (lib == NULL) return NULL;
    st = (LnvX11DragState_ *)lnv_alloc(p->allocator, sizeof(LnvX11DragState_),
                                       LNV_ALIGNOF(LnvX11DragState_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    st->p = p;
    st->lib = lib;
    st->wake_type = wake_type;
    st->drop_x_dip = NAN;
    st->drop_y_dip = NAN;
    if (!lnv_x11_load_api_(lib, &st->api)) {
        lnv_free(p->allocator, st, sizeof(LnvX11DragState_), LNV_ALIGNOF(LnvX11DragState_));
        return NULL;
    }
    lnv_x11_hook_set_(LNV_X11_HOOK_DRAG_, lnv_x11_event_hook_, st);
    st->hook_installed = true;
    return st;
}

void lnv_x11_drag_destroy_(LnvPlatform *p, void *state)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    if (st == NULL) return;
    if (st->hook_installed) {
        lnv_x11_hook_set_(LNV_X11_HOOK_DRAG_, NULL, NULL);
        st->hook_installed = false;
    }
    lnv_x11_free_all_incr_(st);
    if (st->active_shell != NULL && !st->waiting_finished) {
        lnv_x11_send_leave_(st);
    }
    lnv_x11_clear_active_(st, !st->waiting_finished);
    if (st->dpy != NULL && st->owner_win != 0ul) {
        LnvX11ErrorHandlerFn_ prev = st->api.set_error_handler(lnv_x11_trap_handler_);
        (void)st->api.destroy_window(st->dpy, st->owner_win);
        (void)st->api.sync(st->dpy, 0);
        (void)st->api.set_error_handler(prev);
        st->owner_win = 0ul;
    }
    /* Intentionally keep libX11.so.6 loaded to avoid dlclose TLS/atexit crashes. */
    lnv_free(p->allocator, st, sizeof(LnvX11DragState_), LNV_ALIGNOF(LnvX11DragState_));
}

bool lnv_x11_drag_supported_(const void *state)
{
    const LnvX11DragState_ *st = (const LnvX11DragState_ *)state;
    return st != NULL && st->lib != NULL && st->hook_installed;
}

static void lnv_x11_drain_pending_reqs_(LnvPlatform *p, LnvX11DragState_ *st)
{
    LnvX11PendingReq_ *q;
    uint64_t active_id;
    LnvDragPayload_ *pl;

    if (st->pending_reqs == NULL || st->active_shell == NULL) return;
    q = st->pending_reqs;
    st->pending_reqs = NULL;
    st->pending_reqs_tail = NULL;
    st->pending_req_count = 0u;
    active_id = lnv_drag_shell_drag_id_(st->active_shell);
    pl = (p != NULL && p->active_drag_id == active_id) ? p->active_drag_payload : NULL;

    while (q != NULL) {
        LnvX11PendingReq_ *node = q;
        char *atom_name = NULL;
        LnvX11ErrorHandlerFn_ prev;
        bool have = false;
        uint8_t *bytes = NULL;
        size_t len = 0u;
        q = node->next;

        if (st->dpy != NULL && pl != NULL && pl->offer != NULL && pl->offer_ops != NULL &&
            pl->offer_ops->provide_malloc != NULL) {
            lnv_x11_last_error_ = false;
            prev = st->api.set_error_handler(lnv_x11_trap_handler_);
            atom_name = st->api.get_atom_name(st->dpy, node->req.target);
            (void)st->api.sync(st->dpy, 0);
            (void)st->api.set_error_handler(prev);
            if (lnv_x11_last_error_) {
                if (atom_name != NULL) st->api.free_mem(atom_name);
                atom_name = NULL;
            }
            if (atom_name != NULL) {
                bool is_files = false;
                bool dropped_ext = st->dropped && !(st->drop_on_own && st->has_session);
                have = pl->offer_ops->provide_malloc(p, pl, atom_name, dropped_ext,
                                                     &bytes, &len, &is_files);
                if (is_files) st->offer_gave_files = true;
                st->api.free_mem(atom_name);
                pl = (p->active_drag_id == active_id) ? p->active_drag_payload : NULL;
            }
        }
        lnv_x11_reply_selection_bytes_(st, &node->req, have, bytes, len);
        if (st->waiting_finished) {
            st->finish_deadline_ns = lnv_time_now_ns() + LNV_X11_FINISH_TIMEOUT_NS_;
        }
        free(node);
    }
}

void lnv_x11_drag_pump_(LnvPlatform *p, void *state)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    int64_t now = lnv_time_now_ns();
    uint64_t drag_id = 0ull;
    LnvDragAction action = LNV_DRAG_ACTION_NONE;
    LnvResult res = LNV_OK;
    bool accepted = false;
    if (st == NULL) return;

    /* Reap stalled INCR transfers so dead requestors never leak memory. */
    {
        LnvX11IncrTransfer_ **pp = &st->incr_list;
        while (*pp != NULL) {
            if (now >= (*pp)->deadline_ns) {
                LnvX11IncrTransfer_ *dead = *pp;
                *pp = dead->next;
                lnv_x11_free_incr_node_(dead);
            } else {
                pp = &(*pp)->next;
            }
        }
    }

    if (st->active_shell == NULL) return;

    if (st->pending_drop_send) {
        uint64_t active_id = lnv_drag_shell_drag_id_(st->active_shell);
        LnvDragPayload_ *pl = (p != NULL && p->active_drag_id == active_id) ? p->active_drag_payload : NULL;
        unsigned long drop_time = st->pending_drop_time;
        st->pending_drop_send = false;
        if (pl != NULL && pl->offer != NULL && pl->offer_ops != NULL && pl->offer_ops->make_files != NULL) {
            LnvResult mr = pl->offer_ops->make_files(p, pl);
            if (mr != LNV_OK) {
                lnv_x11_send_leave_(st);
                p->own_drag_moves = false;
                lnv_x11_clear_active_(st, true);
                lnv_platform_drag_finish_ex_(p, active_id, LNV_DRAG_ACTION_NONE, mr, false,
                                             false, false, NAN, NAN, false);
                return;
            }
        }
        if (st->cur_target != 0ul) {
            LnvX11Xid_ dst = (st->cur_target_proxy != 0ul) ? st->cur_target_proxy : st->cur_target;
            lnv_x11_send_client_msg_(st, dst, st->cur_target, st->atoms.xdnd_drop,
                                     (long)st->owner_win, 0L, (long)drop_time, 0L, 0L);
            st->finish_deadline_ns = lnv_time_now_ns() + LNV_X11_FINISH_TIMEOUT_NS_;
        }
    }

    lnv_x11_drain_pending_reqs_(p, st);
    if (st->active_shell == NULL) return;

    now = lnv_time_now_ns();
    if (st->waiting_finished && now >= st->finish_deadline_ns) {
        if (st->incr_list != NULL || st->pending_reqs != NULL) {
            /* Keep waiting briefly while an active INCR or lazy transfer is still progressing. */
            st->finish_deadline_ns = now + 500LL * LNV_NS_PER_MS;
        } else {
            lnv_x11_complete_now_(st, LNV_DRAG_ACTION_NONE, LNV_OK, false);
        }
    }
    if (lnv_drag_shell_take_pending_complete_(st->active_shell, &drag_id, &action, &res, &accepted)) {
        bool dropped = st->dropped;
        bool outside = st->drop_outside;
        float dx = st->drop_x_dip;
        float dy = st->drop_y_dip;
        bool own_moves = p->own_drag_moves;
        p->own_drag_moves = false;
        lnv_x11_clear_active_(st, true);
        lnv_platform_drag_finish_ex_(p, drag_id, action, res, accepted,
                                     dropped, outside, dx, dy, own_moves);
    }
}

static unsigned int lnv_x11_detect_drag_button_(const LnvPlatformWindow *src)
{
    uint32_t down = (src != NULL) ? src->pointer_buttons_down : 0u;
    SDL_MouseButtonFlags sdl_down = SDL_GetMouseState(NULL, NULL);
    if ((down & LNV_BUTTON_MASK(LNV_BUTTON_LEFT)) != 0u || (sdl_down & SDL_BUTTON_LMASK) != 0u) {
        return 1u;
    }
    if ((down & LNV_BUTTON_MASK(LNV_BUTTON_RIGHT)) != 0u || (sdl_down & SDL_BUTTON_RMASK) != 0u) {
        return 3u;
    }
    if ((down & LNV_BUTTON_MASK(LNV_BUTTON_MIDDLE)) != 0u || (sdl_down & SDL_BUTTON_MMASK) != 0u) {
        return 2u;
    }
    return 1u;
}

static LnvResult lnv_x11_start_drag_impl_(LnvPlatform *p, LnvX11DragState_ *st,
                                          LnvPlatformWindow *src, uint64_t drag_id,
                                          LnvDragPayload_ *payload, bool do_grab)
{
    SDL_Window *sdlWin;
    SDL_PropertiesID props;
    void *dpy;
    LnvX11Xid_ xwin;
    LnvDragShell_ *shell;
    LnvX11Atom_ *type_atoms = NULL;
    uint32_t type_count = 0u;

    if (st == NULL || src == NULL || payload == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: X11 drag state unavailable");
    }
    sdlWin = (SDL_Window *)lnv_sdl_window_handle_(src);
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: SDL window handle unavailable");
    }
    props = SDL_GetWindowProperties(sdlWin);
    dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    xwin = (LnvX11Xid_)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    if (dpy == NULL || xwin == 0ul || !lnv_x11_ensure_ready_(st, dpy)) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: X11 display or owner window unavailable");
    }

    shell = lnv_drag_shell_create_(drag_id, payload, st->wake_type);
    if (shell == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
    }
    if (!lnv_x11_build_type_atoms_(st, shell, &type_atoms, &type_count)) {
        lnv_drag_shell_unbind_(shell);
        lnv_drag_shell_release_(shell);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: failed to build X11 type list");
    }

    (void)st->api.change_property(dpy, st->owner_win, st->atoms.xdnd_type_list, LNV_X11_XA_ATOM_, 32,
                                  LNV_X11_PROP_MODE_REPLACE_,
                                  (const unsigned char *)type_atoms, (int)type_count);
    (void)st->api.set_selection_owner(dpy, st->atoms.xdnd_selection, st->owner_win, LNV_X11_CURRENT_TIME_);
    (void)st->api.flush(dpy);
    if (st->api.get_selection_owner(dpy, st->atoms.xdnd_selection) != st->owner_win) {
        free(type_atoms);
        lnv_drag_shell_unbind_(shell);
        lnv_drag_shell_release_(shell);
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: failed to acquire XdndSelection");
    }

    lnv_x11_clear_caches_(st);
    st->active_shell = shell;
    st->src_win = xwin;
    st->drag_button = lnv_x11_detect_drag_button_(src);
    st->type_atoms = type_atoms;
    st->type_count = type_count;
    st->has_offer = (payload->offer != NULL);
    st->has_session = (payload->session != NULL);
    st->offer_gave_files = false;
    st->dropped = false;
    st->drop_outside = false;
    st->drop_on_own = false;
    st->has_last_root = false;
    st->drop_x_dip = NAN;
    st->drop_y_dip = NAN;
    st->pending_drop_send = false;
    st->pending_drop_time = 0ul;
    st->cur_target = 0ul;
    st->cur_target_proxy = 0ul;
    st->cur_target_ver = 0L;
    st->waiting_status = false;
    st->target_accepted = false;
    st->has_pending_pos = false;
    st->waiting_finished = false;
    st->accepted_action = LNV_DRAG_ACTION_NONE;

    if (do_grab) {
        /* SDL3 uses XInput2 on X11, so button press establishes an XI2 implicit grab that rejects
         * core XGrabPointer with AlreadyGrabbed. Prefer XIGrabDevice when XI2 is available. */
        if (lnv_x11_ensure_xi2_(st, dpy)) {
            int ptr_id = 0, kbd_id = 0;
            if (lnv_x11_find_xi2_master_pair_(st, dpy, xwin, &ptr_id, &kbd_id)) {
                unsigned char ptr_mask_bytes[4] = {0u, 0u, 0u, 0u};
                LnvX11XIEventMask_ ptr_mask;
                int gr;
                ptr_mask_bytes[LNV_XI_MOTION_ >> 3] |= (unsigned char)(1u << (LNV_XI_MOTION_ & 7));
                ptr_mask_bytes[LNV_XI_BUTTON_RELEASE_ >> 3] |=
                    (unsigned char)(1u << (LNV_XI_BUTTON_RELEASE_ & 7));
                ptr_mask.deviceid = ptr_id;
                ptr_mask.mask_len = (int)sizeof(ptr_mask_bytes);
                ptr_mask.mask = ptr_mask_bytes;
                gr = st->xi.grab_device(dpy, ptr_id, xwin, LNV_X11_CURRENT_TIME_, 0ul,
                                        LNV_XI_GRAB_MODE_ASYNC_, LNV_XI_GRAB_MODE_ASYNC_,
                                        0, &ptr_mask);
                if (gr != LNV_XI_GRAB_SUCCESS_) {
                    lnv_x11_clear_active_(st, true);
                    if (gr == LNV_XI_ALREADY_GRABBED_) {
                        return lnv_platform_fail_(p, LNV_ERR_BUSY,
                                                  "lnv_platform_start_drag: XI2 pointer already grabbed");
                    }
                    return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                              "lnv_platform_start_drag: XI2 pointer grab failed (%d)", gr);
                }
                st->xi_pointer_grabbed = true;
                st->xi_pointer_id = ptr_id;
                if (kbd_id > 0) {
                    unsigned char kbd_mask_bytes[4] = {0u, 0u, 0u, 0u};
                    LnvX11XIEventMask_ kbd_mask;
                    kbd_mask_bytes[LNV_XI_KEY_PRESS_ >> 3] |=
                        (unsigned char)(1u << (LNV_XI_KEY_PRESS_ & 7));
                    kbd_mask.deviceid = kbd_id;
                    kbd_mask.mask_len = (int)sizeof(kbd_mask_bytes);
                    kbd_mask.mask = kbd_mask_bytes;
                    if (st->xi.grab_device(dpy, kbd_id, xwin, LNV_X11_CURRENT_TIME_, 0ul,
                                           LNV_XI_GRAB_MODE_ASYNC_, LNV_XI_GRAB_MODE_ASYNC_,
                                           0, &kbd_mask) == LNV_XI_GRAB_SUCCESS_) {
                        st->xi_keyboard_grabbed = true;
                        st->xi_keyboard_id = kbd_id;
                    }
                }
            } else {
                lnv_x11_clear_active_(st, true);
                return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                          "lnv_platform_start_drag: XI2 master pointer unavailable");
            }
        } else {
            int gr = st->api.grab_pointer(dpy, xwin, 0,
                                          (unsigned int)(LNV_X11_BTN_MOTION_MASK_ |
                                                         LNV_X11_PTR_MOTION_MASK_ |
                                                         LNV_X11_BUTTON_REL_MASK_),
                                          LNV_X11_GRAB_MODE_ASYNC_, LNV_X11_GRAB_MODE_ASYNC_,
                                          0ul, 0ul, LNV_X11_CURRENT_TIME_);
            if (gr != LNV_X11_GRAB_SUCCESS_) {
                lnv_x11_clear_active_(st, true);
                if (gr == LNV_X11_GRAB_ALREADY_) {
                    return lnv_platform_fail_(p, LNV_ERR_BUSY,
                                              "lnv_platform_start_drag: X11 pointer already grabbed");
                }
                return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                          "lnv_platform_start_drag: X11 pointer grab failed (%d)", gr);
            }
            st->pointer_grabbed = true;
            if (st->api.grab_keyboard(dpy, xwin, 0,
                                      LNV_X11_GRAB_MODE_ASYNC_, LNV_X11_GRAB_MODE_ASYNC_,
                                      LNV_X11_CURRENT_TIME_) == LNV_X11_GRAB_SUCCESS_) {
                st->keyboard_grabbed = true;
            }
        }
    }
    lnv_platform_drag_emit_cancel_(p, src);
    return LNV_OK;
}

LnvResult lnv_x11_start_drag_(LnvPlatform *p, void *state, LnvPlatformWindow *src, uint64_t drag_id,
                              LnvDragPayload_ *payload, bool *out_is_sync)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    if (out_is_sync != NULL) *out_is_sync = false;
    return lnv_x11_start_drag_impl_(p, st, src, drag_id, payload, st == NULL || !st->no_grab_for_test);
}

LnvResult lnv_x11_cancel_drag_(LnvPlatform *p, void *state, uint64_t drag_id)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    if (st == NULL || st->active_shell == NULL || lnv_drag_shell_drag_id_(st->active_shell) != drag_id) {
        return LNV_ERR_NOT_FOUND;
    }
    lnv_drag_shell_request_cancel_(st->active_shell);
    if (st->waiting_finished && !st->pending_drop_send) {
        /* Drop already sent: keep XdndSelection and payload alive until XdndFinished or timeout. */
        return LNV_OK;
    }
    lnv_x11_send_leave_(st);
    p->own_drag_moves = false;
    lnv_x11_clear_active_(st, true);
    lnv_platform_drag_finish_ex_(p, drag_id, LNV_DRAG_ACTION_NONE, LNV_OK, false,
                                 false, false, NAN, NAN, false);
    return LNV_OK;
}

void lnv_x11_cleanup_drag_(LnvPlatform *p, void *state, uint64_t drag_id)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    LNV_UNUSED(p);
    LNV_UNUSED(drag_id);
    if (st == NULL) return;
    if (st->active_shell != NULL && !st->waiting_finished) {
        lnv_x11_send_leave_(st);
    }
    lnv_x11_clear_active_(st, !st->waiting_finished);
}

void lnv_x11_drag_set_no_grab_for_test_(void *state, bool no_grab)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    if (st != NULL) st->no_grab_for_test = no_grab;
}

unsigned long lnv_x11_drag_owner_window_(const void *state)
{
    const LnvX11DragState_ *st = (const LnvX11DragState_ *)state;
    return st != NULL ? (unsigned long)st->owner_win : 0ul;
}

void lnv_x11_drag_dispatch_motion_for_test_(void *state, int root_x, int root_y, unsigned long ev_time)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    if (st != NULL) lnv_x11_handle_motion_(st, root_x, root_y, ev_time);
}

void lnv_x11_drag_dispatch_release_for_test_(void *state, unsigned long ev_time)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    if (st != NULL) lnv_x11_handle_release_(st, st->drag_button != 0u ? st->drag_button : 1u, ev_time);
}

void lnv_x11_drag_dispatch_release_button_for_test_(void *state, unsigned int button, unsigned long ev_time)
{
    LnvX11DragState_ *st = (LnvX11DragState_ *)state;
    if (st != NULL) lnv_x11_handle_release_(st, button, ev_time);
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
