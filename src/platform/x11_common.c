/*
 * Lunivect Platform - shared Linux X11 dynamic loader, error trap, and INCR sender (RFC-0040 §6.3, §7.2).
 * SPDX-License-Identifier: MIT
 */
#include "x11_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include "transfer_unix.h"

#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <string.h>

static LnvAtomicU32 lnv_x11c_err_flag_;

static int lnv_x11c_err_handler_(void *dpy, LnvX11ErrorEvent_ *ev)
{
    LNV_UNUSED(dpy);
    LNV_UNUSED(ev);
    lnv_atomic_store_u32(&lnv_x11c_err_flag_, 1u, LNV_ORDER_RELAXED);
    return 0;
}

static bool lnv_x11c_sym_(void *lib, const char *name, void *out)
{
    void *s = dlsym(lib, name);
    if (s == NULL) return false;
    memcpy(out, &s, sizeof(s));
    return true;
}

const LnvX11CApi_ *lnv_x11c_api_(void)
{
    static LnvX11CApi_ api;
    static bool probed = false;
    static bool ok = false;
    if (!probed) {
        void *lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        void *opt;
        probed = true;
        if (lib != NULL &&
            lnv_x11c_sym_(lib, "XInternAtom", &api.intern_atom) &&
            lnv_x11c_sym_(lib, "XGetAtomName", &api.get_atom_name) &&
            lnv_x11c_sym_(lib, "XFree", &api.xfree) &&
            lnv_x11c_sym_(lib, "XDefaultScreen", &api.default_screen) &&
            lnv_x11c_sym_(lib, "XRootWindow", &api.root_window) &&
            lnv_x11c_sym_(lib, "XCreateWindow", &api.create_window) &&
            lnv_x11c_sym_(lib, "XDestroyWindow", &api.destroy_window) &&
            lnv_x11c_sym_(lib, "XSelectInput", &api.select_input) &&
            lnv_x11c_sym_(lib, "XGetWindowAttributes", &api.get_window_attributes) &&
            lnv_x11c_sym_(lib, "XSetSelectionOwner", &api.set_selection_owner) &&
            lnv_x11c_sym_(lib, "XGetSelectionOwner", &api.get_selection_owner) &&
            lnv_x11c_sym_(lib, "XConvertSelection", &api.convert_selection) &&
            lnv_x11c_sym_(lib, "XChangeProperty", &api.change_property) &&
            lnv_x11c_sym_(lib, "XDeleteProperty", &api.delete_property) &&
            lnv_x11c_sym_(lib, "XGetWindowProperty", &api.get_window_property) &&
            lnv_x11c_sym_(lib, "XTranslateCoordinates", &api.translate_coords) &&
            lnv_x11c_sym_(lib, "XQueryPointer", &api.query_pointer) &&
            lnv_x11c_sym_(lib, "XSendEvent", &api.send_event) &&
            lnv_x11c_sym_(lib, "XCheckIfEvent", &api.check_if_event) &&
            lnv_x11c_sym_(lib, "XFlush", &api.flush) &&
            lnv_x11c_sym_(lib, "XSync", &api.sync) &&
            lnv_x11c_sym_(lib, "XConnectionNumber", &api.connection_number) &&
            lnv_x11c_sym_(lib, "XSetErrorHandler", &api.set_error_handler) &&
            lnv_x11c_sym_(lib, "XMaxRequestSize", &api.max_request_size)) {
            opt = dlsym(lib, "XExtendedMaxRequestSize");
            if (opt != NULL) memcpy(&api.extended_max_request_size, &opt, sizeof(opt));
            ok = true;
        }
    }
    return ok ? &api : NULL;
}

bool lnv_x11c_is_x11_driver_(void)
{
    const char *drv = SDL_GetCurrentVideoDriver();
    return drv != NULL && strcmp(drv, "x11") == 0;
}

void *lnv_x11c_sdl_display_(void)
{
    int count = 0;
    SDL_Window **list;
    SDL_Window *extra = NULL;
    SDL_Window *win = NULL;
    void *dpy = NULL;
    if (!lnv_x11c_is_x11_driver_()) return NULL;
    list = SDL_GetWindows(&count);
    if (list != NULL && count > 0) win = list[0];
    SDL_free(list);
    if (win == NULL) win = extra = SDL_CreateWindow("", 1, 1, SDL_WINDOW_HIDDEN);
    if (win != NULL) dpy = SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    if (extra != NULL) SDL_DestroyWindow(extra);
    return dpy;
}

LnvX11ErrorHandlerFn_ lnv_x11c_trap_begin_(const LnvX11CApi_ *api)
{
    lnv_atomic_store_u32(&lnv_x11c_err_flag_, 0u, LNV_ORDER_RELAXED);
    return api->set_error_handler(lnv_x11c_err_handler_);
}

bool lnv_x11c_trap_end_(const LnvX11CApi_ *api, void *dpy, LnvX11ErrorHandlerFn_ prev)
{
    bool err;
    (void)api->sync(dpy, 0);
    (void)api->set_error_handler(prev);
    err = lnv_atomic_load_u32(&lnv_x11c_err_flag_, LNV_ORDER_RELAXED) != 0u;
    return err;
}

size_t lnv_x11c_max_chunk_(const LnvX11CApi_ *api, void *dpy)
{
    long words = 0L;
    size_t bytes;
    if (api->extended_max_request_size != NULL) words = api->extended_max_request_size(dpy);
    if (words <= 0L) words = api->max_request_size(dpy);
    if (words <= 64L) return 4096u;
    bytes = (size_t)(words - 64L) * 4u;
    if (bytes > LNV_X11C_INCR_CHUNK_MAX_) bytes = LNV_X11C_INCR_CHUNK_MAX_;
    if (bytes < 4096u) bytes = 4096u;
    return bytes;
}

LnvX11Xid_ lnv_x11c_create_helper_win_(const LnvX11CApi_ *api, void *dpy, long event_mask)
{
    LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(api);
    LnvX11Xid_ root = api->root_window(dpy, api->default_screen(dpy));
    LnvX11Xid_ w = api->create_window(dpy, root, -100, -100, 1u, 1u, 0u, 0, LNV_X11C_INPUT_ONLY_, NULL, 0ul, NULL);
    if (w != 0ul && event_mask != 0L) (void)api->select_input(dpy, w, event_mask);
    if (lnv_x11c_trap_end_(api, dpy, prev)) return 0ul;
    return w;
}

LnvX11CAtom_ lnv_x11c_answer_prop_(const LnvX11CApi_ *api, void *dpy, char who, uint32_t *turn)
{
    char name[] = "_LNV_SEL_A0";
    name[9] = who;
    name[10] = (char)('0' + (char)(*turn % 8u));
    ++*turn;
    return api->intern_atom(dpy, name, 0);
}

static void lnv_x11c_incr_free_node_(const LnvAllocator *alloc, LnvX11CIncrOut_ *tx)
{
    if (tx == NULL) return;
    if (tx->bytes != NULL) lnv_free(alloc, tx->bytes, tx->len, 1u);
    lnv_free(alloc, tx, sizeof(*tx), LNV_ALIGNOF(LnvX11CIncrOut_));
}

/* Removes the transfer that `requestor` has for `prop` already, and when there are as many as may be at a time, the one that has
 * stood still for the longest time. */
static void lnv_x11c_incr_make_room_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head, LnvX11Xid_ requestor, LnvX11CAtom_ prop)
{
    LnvX11CIncrOut_ **pp = head, **oldest = NULL;
    LnvX11CIncrOut_ *tx;
    uint32_t count = 0u;
    while ((tx = *pp) != NULL) {
        if (tx->requestor == requestor && tx->property == prop) {
            *pp = tx->next;
            lnv_x11c_incr_free_node_(alloc, tx);
            continue;
        }
        if (oldest == NULL || tx->deadline_ns <= (*oldest)->deadline_ns) oldest = pp;
        ++count;
        pp = &tx->next;
    }
    if (count < LNV_X11C_INCR_MOST_) return;
    tx = *oldest;
    *oldest = tx->next;
    lnv_x11c_incr_free_node_(alloc, tx);
}

bool lnv_x11c_incr_start_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head, const LnvX11CApi_ *api, void *dpy,
                          LnvX11CAtom_ a_incr, const LnvX11CSelReqEvent_ *req, LnvX11CAtom_ prop,
                          LnvX11CAtom_ type_atom, const uint8_t *bytes, size_t len, size_t chunk_size,
                          int64_t now_ns, bool send_notify)
{
    LnvX11CIncrOut_ *tx;
    LnvX11ErrorHandlerFn_ prev;
    LnvX11CWinAttr_ attr;
    LnvX11CEvent_ rep;
    unsigned long hint = (unsigned long)len;
    bool err;

    if (len == 0u || bytes == NULL || req->requestor == 0ul || prop == 0ul) return false;
    lnv_x11c_incr_make_room_(alloc, head, req->requestor, prop);
    tx = (LnvX11CIncrOut_ *)lnv_alloc(alloc, sizeof(*tx), LNV_ALIGNOF(LnvX11CIncrOut_));
    if (tx == NULL) return false;
    memset(tx, 0, sizeof(*tx));
    tx->bytes = (uint8_t *)lnv_alloc(alloc, len, 1u);
    if (tx->bytes == NULL) {
        lnv_free(alloc, tx, sizeof(*tx), LNV_ALIGNOF(LnvX11CIncrOut_));
        return false;
    }
    memcpy(tx->bytes, bytes, len);
    tx->requestor = req->requestor;
    tx->property = prop;
    tx->target = type_atom;
    tx->len = len;
    tx->offset = 0u;
    tx->chunk_size = chunk_size > 0u ? chunk_size : 4096u;
    tx->deadline_ns = now_ns + LNV_UNIX_IDLE_TIMEOUT_NS_;

    prev = lnv_x11c_trap_begin_(api);
    /* Preserve any existing mask on the requestor so we never clobber an in-process window's events. */
    memset(&attr, 0, sizeof(attr));
    if (api->get_window_attributes(dpy, req->requestor, &attr) != 0) {
        if ((attr.your_event_mask & LNV_X11C_PROP_CHANGE_MASK_) == 0L) {
            (void)api->select_input(dpy, req->requestor, attr.your_event_mask | LNV_X11C_PROP_CHANGE_MASK_);
        }
    }
    (void)api->change_property(dpy, req->requestor, prop, a_incr, 32, LNV_X11C_PROP_REPLACE_,
                               (const unsigned char *)&hint, 1);
    if (send_notify) {
        memset(&rep, 0, sizeof(rep));
        rep.xselection.type = LNV_X11C_SELECTION_NOTIFY_;
        rep.xselection.display = dpy;
        rep.xselection.requestor = req->requestor;
        rep.xselection.selection = req->selection;
        rep.xselection.target = req->target;
        rep.xselection.property = prop;
        rep.xselection.time = req->time;
        (void)api->send_event(dpy, req->requestor, 0, LNV_X11C_NO_EVENT_MASK_, &rep);
    }
    err = lnv_x11c_trap_end_(api, dpy, prev);
    if (err) {
        lnv_x11c_incr_free_node_(alloc, tx);
        return false;
    }
    tx->next = *head;
    *head = tx;
    return true;
}

bool lnv_x11c_incr_on_prop_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head, const LnvX11CApi_ *api, void *dpy,
                            const LnvX11CPropertyEvent_ *ev, int64_t now_ns)
{
    LnvX11CIncrOut_ **pp = head;
    if (ev->state != LNV_X11C_PROP_DELETE_) return false;
    while (*pp != NULL) {
        LnvX11CIncrOut_ *tx = *pp;
        if (tx->requestor == ev->window && tx->property == ev->atom) {
            LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(api);
            bool done = false;
            bool err;
            if (tx->offset < tx->len) {
                size_t take = tx->len - tx->offset;
                if (take > tx->chunk_size) take = tx->chunk_size;
                (void)api->change_property(dpy, tx->requestor, tx->property, tx->target, 8, LNV_X11C_PROP_REPLACE_,
                                           tx->bytes + tx->offset, (int)take);
                tx->offset += take;
            } else {
                static const unsigned char empty = 0u;
                (void)api->change_property(dpy, tx->requestor, tx->property, tx->target, 8, LNV_X11C_PROP_REPLACE_,
                                           &empty, 0);
                done = true;
            }
            err = lnv_x11c_trap_end_(api, dpy, prev);
            if (done || err) {
                *pp = tx->next;
                lnv_x11c_incr_free_node_(alloc, tx);
            } else {
                tx->deadline_ns = now_ns + LNV_UNIX_IDLE_TIMEOUT_NS_;
            }
            return true;
        }
        pp = &(*pp)->next;
    }
    return false;
}

void lnv_x11c_incr_pump_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head, int64_t now_ns)
{
    LnvX11CIncrOut_ **pp = head;
    while (*pp != NULL) {
        LnvX11CIncrOut_ *tx = *pp;
        if (now_ns >= tx->deadline_ns) {
            *pp = tx->next;
            lnv_x11c_incr_free_node_(alloc, tx);
        } else {
            pp = &(*pp)->next;
        }
    }
}

void lnv_x11c_incr_clear_(const LnvAllocator *alloc, LnvX11CIncrOut_ **head)
{
    LnvX11CIncrOut_ *cur = *head;
    *head = NULL;
    while (cur != NULL) {
        LnvX11CIncrOut_ *next = cur->next;
        lnv_x11c_incr_free_node_(alloc, cur);
        cur = next;
    }
}

#endif
