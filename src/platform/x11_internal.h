/*
 * Lunivect Platform - internal: what the X11 parts share (drag_out_x11.c, hotkeys_x11.c,
 * x11_common.c, clipboard_x11.c, clipboard_offer_x11.c, drop_in_x11.c).
 * SPDX-License-Identifier: MIT
 * Not installed. The headers of Xlib are not used: their macros (None, Bool, Status) would reach the whole single-file build.
 */
#ifndef LUNIVECT_SRC_PLATFORM_X11_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_X11_INTERNAL_H

#include "lunivect/config.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include "platform_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

#define LNV_X11_KEY_PRESS_   2
#define LNV_X11_KEY_RELEASE_ 3

typedef unsigned long LnvX11Xid_;

typedef struct LnvX11KeyEvent_ {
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
    unsigned int keycode;
    int same_screen;
} LnvX11KeyEvent_;

typedef struct LnvX11ErrorEvent_ {
    int type;
    void *display;
    LnvX11Xid_ resourceid;
    unsigned long serial;
    unsigned char error_code;
    unsigned char request_code;
    unsigned char minor_code;
} LnvX11ErrorEvent_;

typedef int (*LnvX11ErrorHandlerFn_)(void *dpy, LnvX11ErrorEvent_ *ev);

/*
 * SDL has room for one function that sees every X11 event before it does (SDL_SetX11EventHook), so x11_hook.c shares it out.
 * The functions are asked in the order of the numbers, until one returns false: then neither the others nor SDL see the
 * event. `xevent` is an XEvent. NULL takes a function away. Platform thread only.
 */
#define LNV_X11_HOOK_HOTKEYS_ 0u
#define LNV_X11_HOOK_CLIP_    1u
#define LNV_X11_HOOK_DROP_IN_ 2u
#define LNV_X11_HOOK_DRAG_    3u
#define LNV_X11_HOOK_COUNT_   4u
typedef bool (*LnvX11HookFn_)(void *user, const void *xevent);
void lnv_x11_hook_set_(uint32_t who, LnvX11HookFn_ fn, void *user);

/* ---- Shared X11 protocol ABI for clipboard & drop-in (prefixed LnvX11C* to avoid drag_out_x11.c clashes) ---- */

#define LNV_X11C_PROPERTY_NOTIFY_   28
#define LNV_X11C_SELECTION_CLEAR_   29
#define LNV_X11C_SELECTION_REQUEST_ 30
#define LNV_X11C_SELECTION_NOTIFY_  31
#define LNV_X11C_CLIENT_MESSAGE_    33

#define LNV_X11C_PROP_NEW_VALUE_    0
#define LNV_X11C_PROP_DELETE_       1
#define LNV_X11C_PROP_REPLACE_      0
#define LNV_X11C_INPUT_ONLY_        2u
#define LNV_X11C_ANY_PROP_TYPE_     0UL
#define LNV_X11C_CURRENT_TIME_      0UL
#define LNV_X11C_XA_ATOM_           4UL
#define LNV_X11C_XA_INTEGER_        19UL
#define LNV_X11C_XA_STRING_         31UL
#define LNV_X11C_XA_WINDOW_         33UL
#define LNV_X11C_NO_EVENT_MASK_     0L
#define LNV_X11C_PROP_CHANGE_MASK_  4194304L
#define LNV_X11C_INCR_CHUNK_MAX_    (256u * 1024u)

#define LNV_X11C_SHIFT_MASK_        1u
#define LNV_X11C_CONTROL_MASK_      4u
#define LNV_X11C_MOD1_MASK_         8u
#define LNV_X11C_MOD4_MASK_         64u

typedef unsigned long LnvX11CAtom_;

typedef struct LnvX11CAnyEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
} LnvX11CAnyEvent_;

typedef struct LnvX11CPropertyEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11CAtom_ atom;
    unsigned long time;
    int state;
} LnvX11CPropertyEvent_;

typedef struct LnvX11CSelClearEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11CAtom_ selection;
    unsigned long time;
} LnvX11CSelClearEvent_;

typedef struct LnvX11CSelReqEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ owner;
    LnvX11Xid_ requestor;
    LnvX11CAtom_ selection;
    LnvX11CAtom_ target;
    LnvX11CAtom_ property;
    unsigned long time;
} LnvX11CSelReqEvent_;

typedef struct LnvX11CSelEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ requestor;
    LnvX11CAtom_ selection;
    LnvX11CAtom_ target;
    LnvX11CAtom_ property;
    unsigned long time;
} LnvX11CSelEvent_;

typedef struct LnvX11CClientMsgEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11CAtom_ message_type;
    int format;
    union {
        char b[20];
        short s[10];
        long l[5];
    } data;
} LnvX11CClientMsgEvent_;

typedef union LnvX11CEvent_ {
    int type;
    LnvX11CAnyEvent_ xany;
    LnvX11CPropertyEvent_ xproperty;
    LnvX11CSelClearEvent_ xselectionclear;
    LnvX11CSelReqEvent_ xselectionrequest;
    LnvX11CSelEvent_ xselection;
    LnvX11CClientMsgEvent_ xclient;
    long pad[24];
} LnvX11CEvent_;

typedef struct LnvX11CWinAttr_ {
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
} LnvX11CWinAttr_;

typedef struct LnvX11CApi_ {
    LnvX11CAtom_ (*intern_atom)(void *dpy, const char *name, int only_if_exists);
    char *(*get_atom_name)(void *dpy, LnvX11CAtom_ atom);
    int (*xfree)(void *data);
    int (*default_screen)(void *dpy);
    LnvX11Xid_ (*root_window)(void *dpy, int screen);
    LnvX11Xid_ (*create_window)(void *dpy, LnvX11Xid_ parent, int x, int y,
                                 unsigned int w, unsigned int h, unsigned int bw,
                                 int depth, unsigned int cls, void *visual,
                                 unsigned long valuemask, void *attrs);
    int (*destroy_window)(void *dpy, LnvX11Xid_ w);
    int (*select_input)(void *dpy, LnvX11Xid_ w, long event_mask);
    int (*get_window_attributes)(void *dpy, LnvX11Xid_ w, LnvX11CWinAttr_ *attr);
    int (*set_selection_owner)(void *dpy, LnvX11CAtom_ sel, LnvX11Xid_ owner, unsigned long time);
    LnvX11Xid_ (*get_selection_owner)(void *dpy, LnvX11CAtom_ sel);
    int (*convert_selection)(void *dpy, LnvX11CAtom_ sel, LnvX11CAtom_ target, LnvX11CAtom_ prop,
                             LnvX11Xid_ requestor, unsigned long time);
    int (*change_property)(void *dpy, LnvX11Xid_ w, LnvX11CAtom_ prop, LnvX11CAtom_ type,
                           int format, int mode, const unsigned char *data, int nelements);
    int (*delete_property)(void *dpy, LnvX11Xid_ w, LnvX11CAtom_ prop);
    int (*get_window_property)(void *dpy, LnvX11Xid_ w, LnvX11CAtom_ prop, long long_offset,
                               long long_length, int del, LnvX11CAtom_ req_type,
                               LnvX11CAtom_ *actual_type, int *actual_format,
                               unsigned long *nitems, unsigned long *bytes_after,
                               unsigned char **prop_return);
    int (*translate_coords)(void *dpy, LnvX11Xid_ src_w, LnvX11Xid_ dst_w,
                            int src_x, int src_y, int *dst_x, int *dst_y, LnvX11Xid_ *child_ret);
    int (*query_pointer)(void *dpy, LnvX11Xid_ w, LnvX11Xid_ *root_ret, LnvX11Xid_ *child_ret,
                         int *root_x, int *root_y, int *win_x, int *win_y, unsigned int *mask_ret);
    int (*send_event)(void *dpy, LnvX11Xid_ w, int propagate, long event_mask, LnvX11CEvent_ *ev);
    int (*check_if_event)(void *dpy, LnvX11CEvent_ *ev_out,
                          int (*predicate)(void *dpy, LnvX11CEvent_ *ev, char *arg), char *arg);
    int (*flush)(void *dpy);
    int (*sync)(void *dpy, int discard);
    int (*connection_number)(void *dpy);
    LnvX11ErrorHandlerFn_ (*set_error_handler)(LnvX11ErrorHandlerFn_ handler);
    long (*max_request_size)(void *dpy);
    long (*extended_max_request_size)(void *dpy);
} LnvX11CApi_;

/* Shared INCR outgoing transfer list (clipboard_x11.c). Each has its own copy of the content. */
#define LNV_X11C_INCR_MOST_ 16u
typedef struct LnvX11CIncrOut_ {
    LnvX11Xid_ requestor;
    LnvX11CAtom_ property;
    LnvX11CAtom_ target;
    uint8_t *bytes;
    size_t len;
    size_t chunk_size;
    int64_t deadline_ns;
    size_t offset;
    struct LnvX11CIncrOut_ *next;
} LnvX11CIncrOut_;

/* x11_common.c */
const LnvX11CApi_ *lnv_x11c_api_(void);
bool lnv_x11c_is_x11_driver_(void);
void *lnv_x11c_sdl_display_(void);
LnvX11ErrorHandlerFn_ lnv_x11c_trap_begin_(const LnvX11CApi_ *api);
bool lnv_x11c_trap_end_(const LnvX11CApi_ *api, void *dpy, LnvX11ErrorHandlerFn_ prev);
size_t lnv_x11c_max_chunk_(const LnvX11CApi_ *api, void *dpy);
LnvX11Xid_ lnv_x11c_create_helper_win_(const LnvX11CApi_ *api, void *dpy, long event_mask);
bool lnv_x11c_incr_start_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head, const LnvX11CApi_ *api, void *dpy,
                          LnvX11CAtom_ a_incr, const LnvX11CSelReqEvent_ *req, LnvX11CAtom_ prop,
                          LnvX11CAtom_ type_atom, const uint8_t *bytes, size_t len, size_t chunk_size,
                          int64_t now_ns, bool send_notify);
bool lnv_x11c_incr_on_prop_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head, const LnvX11CApi_ *api, void *dpy,
                            const LnvX11CPropertyEvent_ *ev, int64_t now_ns);
/* A name for the property that the next answer is written to, another one each time: an answer that comes too late cannot take
 * the place of the one we are waiting for. `who`: a letter for the one that asks. */
LnvX11CAtom_ lnv_x11c_answer_prop_(const LnvX11CApi_ *api, void *dpy, char who, uint32_t *turn);
void lnv_x11c_incr_pump_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head, int64_t now_ns);
void lnv_x11c_incr_clear_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head);

/* clipboard_x11.c (eager X11 CLIPBOARD core + decoupled hook slots for clipboard_offer_x11.c) */
typedef struct LnvX11ClipHooks_ {
    void (*on_clear)(LnvPlatform *p);
    bool (*has_offer)(const LnvPlatform *p);
    uint32_t (*list_offer_atoms)(LnvPlatform *p, LnvX11CAtom_ *out, uint32_t cap);
    bool (*provide_atom)(LnvPlatform *p, LnvX11CAtom_ target, uint8_t **out_bytes, size_t *out_len,
                         size_t *out_cap, LnvX11CAtom_ *out_type, bool *out_free);
    bool (*on_async_sel_notify)(LnvPlatform *p, const LnvX11CSelEvent_ *ev);
    bool (*on_async_prop_notify)(LnvPlatform *p, const LnvX11CPropertyEvent_ *ev);
    bool (*has_async_active)(const LnvPlatform *p);
} LnvX11ClipHooks_;

LnvResult lnv_x11_clip_set_text_(LnvPlatform *p, const char *utf8);
LnvResult lnv_x11_clip_get_text_(LnvPlatform *p, LnvStrBuf *out);
LnvResult lnv_x11_clip_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count);
LnvResult lnv_x11_clip_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size);
bool lnv_x11_clip_has_format_(LnvPlatform *p, const char *mime_type);
LnvResult lnv_x11_clip_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);
LnvResult lnv_x11_clip_clear_(LnvPlatform *p);
void lnv_x11_clip_pump_(LnvPlatform *p);
bool lnv_x11_clip_has_pending_(const LnvPlatform *p);
void lnv_x11_clip_destroy_(LnvPlatform *p);

/* Internal bridge used ONLY by clipboard_offer_x11.c (never referenced by hello-ui). */
bool lnv_x11_clip_ensure_bridge_(LnvPlatform *p, const LnvX11ClipHooks_ *hooks, const LnvX11CApi_ **out_api,
                                 void **out_dpy, LnvX11Xid_ *out_win, LnvX11CAtom_ *out_clip_atom,
                                 LnvX11CAtom_ *out_targets_atom, LnvX11CAtom_ *out_incr_atom);
LnvResult lnv_x11_clip_take_owner_(LnvPlatform *p, const char *fn);
LnvResult lnv_x11_clip_save_targets_(LnvPlatform *p, uint32_t timeout_ms, const char *fn);

/* clipboard_offer_x11.c */
LnvResult lnv_x11_clip_offer_put_(LnvPlatform *p, struct LnvClipOffer_ *o, const char *fn);
LnvResult lnv_x11_clip_offer_flush_(LnvPlatform *p, uint32_t timeout_ms, const char *fn);

/* X11 overlay windows (activation_x11.c; RFC-0030 §4.2 Linux · X11) */
bool lnv_x11_has_compositor_(void);
unsigned long lnv_x11_find_argb32_visual_(void);
bool lnv_x11_create_argb32_window_(int width, int height, uint32_t win_flags, void **out_dpy,
                                   unsigned long *out_win, unsigned long *out_cmap);
void lnv_x11_destroy_argb32_window_(void *dpy, unsigned long win, unsigned long cmap);
bool lnv_x11_has_shape_ext_(void);
bool lnv_x11_window_has_depth32_(const LnvPlatformWindow *w);
LnvResult lnv_x11_window_set_click_through_(LnvPlatform *p, LnvPlatformWindow *w, bool enabled);
LnvResult lnv_x11_window_set_opacity_(LnvPlatform *p, LnvPlatformWindow *w, float opacity);
unsigned long lnv_x11_bg_pixel_(int depth, unsigned long rmask, unsigned long gmask,
                                unsigned long bmask, LnvColor8 color, bool premul_alpha);
LnvResult lnv_x11_window_set_background_(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color);
void lnv_x11_window_set_no_activate_hints_(const LnvPlatformWindow *w);
void lnv_x11_window_before_show_no_activate_(const LnvPlatformWindow *w,
                                             unsigned long *out_prev_focus,
                                             int *out_prev_revert);
void lnv_x11_window_after_show_no_activate_(const LnvPlatformWindow *w,
                                            unsigned long prev_focus,
                                            int prev_revert);

LNV_EXTERN_C_END

#endif

#endif /* LUNIVECT_SRC_PLATFORM_X11_INTERNAL_H */
