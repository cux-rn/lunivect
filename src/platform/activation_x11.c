/*
 * Lunivect Platform - Linux X11 window raise with DESKTOP_STARTUP_ID, _NET_STARTUP_ID,
 * _NET_ACTIVE_WINDOW, and startup-notification remove broadcast (KI-1096, RFC-0032 §2.2).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "x11_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LNV_X11_SUBSTRUCT_NOTIFY_MASK_   (1L << 19)
#define LNV_X11_SUBSTRUCT_REDIRECT_MASK_ (1L << 20)
#define LNV_X11_XA_ATOM_                 4UL
#define LNV_X11_XA_CARDINAL_             6UL
#define LNV_X11_XA_STRING_               31UL
#define LNV_X11_TRUE_COLOR_              4
#define LNV_X11_INPUT_OUTPUT_            1U
#define LNV_X11_ALLOC_NONE_              0
#define LNV_X11_CW_BACK_PIXEL_           (1UL << 1)
#define LNV_X11_CW_BORDER_PIXEL_         (1UL << 3)
#define LNV_X11_CW_COLORMAP_             (1UL << 13)
#define LNV_X11_VIS_ID_MASK_             0x1L
#define LNV_X11_VIS_SCREEN_MASK_         0x2L
#define LNV_X11_VIS_DEPTH_MASK_          0x4L
#define LNV_X11_VIS_CLASS_MASK_          0x8L
#define LNV_X11_IS_VIEWABLE_             2
#define LNV_X11_REVERT_TO_PARENT_        2
#define LNV_X11_SHAPE_SET_               0
#define LNV_X11_SHAPE_INPUT_             2
#define LNV_X11_SHAPE_UNSORTED_          0

typedef struct LnvX11SetWinAttr_ {
    unsigned long background_pixmap;
    unsigned long background_pixel;
    unsigned long border_pixmap;
    unsigned long border_pixel;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    int save_under;
    long event_mask;
    long do_not_propagate_mask;
    int override_redirect;
    unsigned long colormap;
    unsigned long cursor;
} LnvX11SetWinAttr_;

typedef struct LnvX11VisualInfo_ {
    void *visual;
    unsigned long visualid;
    int screen;
    int depth;
    int cls;
    unsigned long red_mask;
    unsigned long green_mask;
    unsigned long blue_mask;
    int colormap_size;
    int bits_per_rgb;
} LnvX11VisualInfo_;

typedef struct LnvX11OvX11Api_ {
    LnvX11VisualInfo_ *(*get_visual_info)(void *dpy, long vinfo_mask, LnvX11VisualInfo_ *vinfo_tmpl, int *nitems);
    int (*match_visual_info)(void *dpy, int screen, int depth, int cls, LnvX11VisualInfo_ *vinfo_ret);
    unsigned long (*create_colormap)(void *dpy, LnvX11Xid_ w, void *visual, int alloc);
    int (*free_colormap)(void *dpy, unsigned long cmap);
    int (*get_input_focus)(void *dpy, LnvX11Xid_ *focus_ret, int *revert_to_ret);
    int (*set_input_focus)(void *dpy, LnvX11Xid_ focus, int revert_to, unsigned long time);
    unsigned long (*visual_id_from_visual)(void *visual);
    int (*set_window_background)(void *dpy, LnvX11Xid_ w, unsigned long background_pixel);
    int (*set_window_background_pixmap)(void *dpy, LnvX11Xid_ w, unsigned long background_pixmap);
} LnvX11OvX11Api_;

typedef struct LnvX11ShapeApi_ {
    int (*query_extension)(void *dpy, int *event_base, int *error_base);
    void (*combine_rectangles)(void *dpy, LnvX11Xid_ dest, int dest_kind, int x_off, int y_off,
                               void *rects, int n_rects, int op, int ordering);
    void (*combine_mask)(void *dpy, LnvX11Xid_ dest, int dest_kind, int x_off, int y_off,
                         LnvX11Xid_ src, int op);
} LnvX11ShapeApi_;

static bool lnv_x11_ov_sym_(void *lib, const char *name, void *out)
{
    void *s = dlsym(lib, name);
    if (s == NULL) return false;
    memcpy(out, &s, sizeof(s));
    return true;
}

static const LnvX11OvX11Api_ *lnv_x11_ov_api_(void)
{
    static LnvX11OvX11Api_ api;
    static bool probed = false;
    static bool ok = false;
    if (!probed) {
        void *lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        probed = true;
        if (lib != NULL &&
            lnv_x11_ov_sym_(lib, "XGetVisualInfo", &api.get_visual_info) &&
            lnv_x11_ov_sym_(lib, "XMatchVisualInfo", &api.match_visual_info) &&
            lnv_x11_ov_sym_(lib, "XCreateColormap", &api.create_colormap) &&
            lnv_x11_ov_sym_(lib, "XFreeColormap", &api.free_colormap) &&
            lnv_x11_ov_sym_(lib, "XGetInputFocus", &api.get_input_focus) &&
            lnv_x11_ov_sym_(lib, "XSetInputFocus", &api.set_input_focus) &&
            lnv_x11_ov_sym_(lib, "XVisualIDFromVisual", &api.visual_id_from_visual) &&
            lnv_x11_ov_sym_(lib, "XSetWindowBackground", &api.set_window_background) &&
            lnv_x11_ov_sym_(lib, "XSetWindowBackgroundPixmap", &api.set_window_background_pixmap)) {
            ok = true;
        }
    }
    return ok ? &api : NULL;
}

static const LnvX11ShapeApi_ *lnv_x11_shape_api_(void)
{
    static LnvX11ShapeApi_ api;
    static bool probed = false;
    static bool ok = false;
    if (!probed) {
        void *lib = dlopen("libXext.so.6", RTLD_LAZY | RTLD_LOCAL);
        probed = true;
        if (lib != NULL &&
            lnv_x11_ov_sym_(lib, "XShapeQueryExtension", &api.query_extension) &&
            lnv_x11_ov_sym_(lib, "XShapeCombineRectangles", &api.combine_rectangles) &&
            lnv_x11_ov_sym_(lib, "XShapeCombineMask", &api.combine_mask)) {
            ok = true;
        }
    }
    return ok ? &api : NULL;
}

static LnvX11Xid_ lnv_x11_win_xid_(const LnvPlatformWindow *w)
{
    SDL_Window *sdl_win;
    if (w == NULL) return 0ul;
    if (w->surface.kind == LNV_NATIVE_SURFACE_XLIB && w->surface.window_id != 0u) {
        return (LnvX11Xid_)w->surface.window_id;
    }
    sdl_win = (SDL_Window *)lnv_sdl_window_handle_(w);
    if (sdl_win == NULL) return 0ul;
    return (LnvX11Xid_)SDL_GetNumberProperty(SDL_GetWindowProperties(sdl_win),
                                             SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
}

bool lnv_x11_has_compositor_(void)
{
    const LnvX11CApi_ *api;
    void *dpy;
    int screen;
    char atom_name[32];
    LnvX11CAtom_ cm_atom;
    if (!lnv_x11c_is_x11_driver_()) return false;
    api = lnv_x11c_api_();
    dpy = lnv_x11c_sdl_display_();
    if (api == NULL || dpy == NULL) return false;
    screen = api->default_screen(dpy);
    (void)snprintf(atom_name, sizeof(atom_name), "_NET_WM_CM_S%d", screen);
    cm_atom = api->intern_atom(dpy, atom_name, 1);
    return cm_atom != 0ul && api->get_selection_owner(dpy, cm_atom) != 0ul;
}

static bool lnv_x11_pick_argb32_visual_(void *dpy, const LnvX11CApi_ *api, const LnvX11OvX11Api_ *ov,
                                        LnvX11VisualInfo_ *out_vi)
{
    int screen = api->default_screen(dpy);
    int n = 0, i;
    LnvX11VisualInfo_ tmpl;
    LnvX11VisualInfo_ *list;

    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.screen = screen;
    tmpl.depth = 32;
    tmpl.cls = LNV_X11_TRUE_COLOR_;
    list = ov->get_visual_info(dpy, LNV_X11_VIS_SCREEN_MASK_ | LNV_X11_VIS_DEPTH_MASK_ | LNV_X11_VIS_CLASS_MASK_,
                               &tmpl, &n);
    if (list != NULL && n > 0) {
        /* Prefer standard ARGB8888 channel layout (R=0xff0000, G=0xff00, B=0xff) for GLX/Vulkan/XComposite. */
        *out_vi = list[0];
        for (i = 0; i < n; ++i) {
            if (list[i].red_mask == 0xFF0000ul && list[i].green_mask == 0xFF00ul && list[i].blue_mask == 0xFFul) {
                *out_vi = list[i];
                break;
            }
        }
        (void)api->xfree(list);
        return out_vi->visual != NULL && out_vi->visualid != 0ul;
    }
    if (list != NULL) (void)api->xfree(list);
    if (ov->match_visual_info(dpy, screen, 32, LNV_X11_TRUE_COLOR_, out_vi) != 0) {
        return out_vi->visual != NULL && out_vi->visualid != 0ul;
    }
    return false;
}

unsigned long lnv_x11_find_argb32_visual_(void)
{
    const LnvX11CApi_ *api;
    const LnvX11OvX11Api_ *ov;
    void *dpy;
    LnvX11VisualInfo_ vi;

    if (!lnv_x11c_is_x11_driver_()) return 0ul;
    api = lnv_x11c_api_();
    ov = lnv_x11_ov_api_();
    dpy = lnv_x11c_sdl_display_();
    if (api == NULL || ov == NULL || dpy == NULL) return 0ul;
    if (!lnv_x11_pick_argb32_visual_(dpy, api, ov, &vi)) return 0ul;
    return vi.visualid;
}

/* Set ICCCM/EWMH metadata properties skipped by SDL3's X11_CreateWindow when wrapping an external
 * 32-bit ARGB window (WM_CLASS, WM_CLIENT_MACHINE, _NET_WM_PID, WM_PROTOCOLS with _NET_WM_PING,
 * _NET_WM_WINDOW_TYPE, WM_HINTS.input, and never setting _NET_WM_BYPASS_COMPOSITOR = 1). */
static void lnv_x11_init_argb32_wm_props_(const LnvX11CApi_ *api, void *dpy, LnvX11Xid_ win, uint32_t win_flags)
{
    LnvX11CAtom_ a_proto, a_cls, a_mach, a_pid, a_wtype, a_bypass, a_wm_hints;
    LnvX11CAtom_ protos[2];
    int nproto = 0;

    /* Ensure _MOTIF_WM_HINTS exists so SDL_SetWindowBordered writes it instead of falling back to
     * XSetTransientForHint(root) on WM-less servers. */
    (void)api->intern_atom(dpy, "_MOTIF_WM_HINTS", 0);

    a_proto = api->intern_atom(dpy, "WM_PROTOCOLS", 0);
    protos[nproto] = api->intern_atom(dpy, "WM_DELETE_WINDOW", 0);
    if (protos[nproto] != 0ul) ++nproto;
    protos[nproto] = api->intern_atom(dpy, "_NET_WM_PING", 0);
    if (protos[nproto] != 0ul) ++nproto;
    if (a_proto != 0ul && nproto > 0) {
        (void)api->change_property(dpy, win, a_proto, LNV_X11_XA_ATOM_, 32,
                                   LNV_X11C_PROP_REPLACE_, (const unsigned char *)protos, nproto);
    }

    a_cls = api->intern_atom(dpy, "WM_CLASS", 0);
    if (a_cls != 0ul) {
        char exe_buf[512];
        char cls_buf[1024];
        const char *app_id = SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING);
        const char *res_name = NULL;
        const char *res_class;
        ssize_t rlen = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1u);
        size_t n1, n2;
        if (rlen > 0) {
            const char *slash;
            exe_buf[(size_t)rlen] = '\0';
            slash = strrchr(exe_buf, '/');
            res_name = (slash != NULL && slash[1] != '\0') ? (slash + 1) : exe_buf;
        }
        if (res_name == NULL || res_name[0] == '\0') {
            res_name = (app_id != NULL && app_id[0] != '\0') ? app_id : "SDL_App";
        }
        res_class = (app_id != NULL && app_id[0] != '\0') ? app_id : res_name;
        n1 = strlen(res_name);
        n2 = strlen(res_class);
        if (n1 + 1u + n2 + 1u <= sizeof(cls_buf)) {
            memcpy(cls_buf, res_name, n1 + 1u);
            memcpy(cls_buf + n1 + 1u, res_class, n2 + 1u);
            (void)api->change_property(dpy, win, a_cls, LNV_X11_XA_STRING_, 8,
                                       LNV_X11C_PROP_REPLACE_,
                                       (const unsigned char *)cls_buf, (int)(n1 + 1u + n2 + 1u));
        }
    }

    a_mach = api->intern_atom(dpy, "WM_CLIENT_MACHINE", 0);
    if (a_mach != 0ul) {
        char host_buf[256];
        if (gethostname(host_buf, sizeof(host_buf) - 1u) == 0) {
            host_buf[sizeof(host_buf) - 1u] = '\0';
            if (host_buf[0] != '\0') {
                (void)api->change_property(dpy, win, a_mach, LNV_X11_XA_STRING_, 8,
                                           LNV_X11C_PROP_REPLACE_,
                                           (const unsigned char *)host_buf, (int)strlen(host_buf));
            }
        }
    }

    a_pid = api->intern_atom(dpy, "_NET_WM_PID", 0);
    if (a_pid != 0ul) {
        long pid = (long)getpid();
        if (pid > 0L) {
            (void)api->change_property(dpy, win, a_pid, LNV_X11_XA_CARDINAL_, 32,
                                       LNV_X11C_PROP_REPLACE_, (const unsigned char *)&pid, 1);
        }
    }

    a_wtype = api->intern_atom(dpy, "_NET_WM_WINDOW_TYPE", 0);
    if (a_wtype != 0ul) {
        LnvX11CAtom_ wtype = api->intern_atom(
            dpy,
            (win_flags & LNV_PLATFORM_WINDOW_UTILITY) != 0u ? "_NET_WM_WINDOW_TYPE_UTILITY"
                                                            : "_NET_WM_WINDOW_TYPE_NORMAL",
            0);
        if (wtype != 0ul) {
            (void)api->change_property(dpy, win, a_wtype, LNV_X11_XA_ATOM_, 32,
                                       LNV_X11C_PROP_REPLACE_, (const unsigned char *)&wtype, 1);
        }
    }

    /* Value 2 asks EWMH compositors never to bypass compositing on a 32-bit ARGB window. */
    a_bypass = api->intern_atom(dpy, "_NET_WM_BYPASS_COMPOSITOR", 0);
    if (a_bypass != 0ul) {
        long keep_composited = 2L;
        (void)api->change_property(dpy, win, a_bypass, LNV_X11_XA_CARDINAL_, 32,
                                   LNV_X11C_PROP_REPLACE_, (const unsigned char *)&keep_composited, 1);
    }

    a_wm_hints = api->intern_atom(dpy, "WM_HINTS", 0);
    if (a_wm_hints != 0ul) {
        long hints[9];
        memset(hints, 0, sizeof(hints));
        hints[0] = 1L; /* InputHint */
        hints[1] = (win_flags & LNV_PLATFORM_WINDOW_NO_ACTIVATE) != 0u ? 0L : 1L;
        (void)api->change_property(dpy, win, a_wm_hints, a_wm_hints, 32,
                                   LNV_X11C_PROP_REPLACE_, (const unsigned char *)hints, 9);
    }
}

bool lnv_x11_create_argb32_window_(int width, int height, uint32_t win_flags, void **out_dpy,
                                   unsigned long *out_win, unsigned long *out_cmap)
{
    const LnvX11CApi_ *api;
    const LnvX11OvX11Api_ *ov;
    void *dpy;
    LnvX11VisualInfo_ vi;
    LnvX11Xid_ root, win;
    unsigned long cmap;
    LnvX11SetWinAttr_ attr;
    LnvX11ErrorHandlerFn_ prev;
    bool err;

    if (out_dpy != NULL) *out_dpy = NULL;
    if (out_win != NULL) *out_win = 0ul;
    if (out_cmap != NULL) *out_cmap = 0ul;
    if (!lnv_x11c_is_x11_driver_()) return false;
    api = lnv_x11c_api_();
    ov = lnv_x11_ov_api_();
    dpy = lnv_x11c_sdl_display_();
    if (api == NULL || ov == NULL || dpy == NULL) return false;
    if (!lnv_x11_pick_argb32_visual_(dpy, api, ov, &vi)) return false;

    root = api->root_window(dpy, vi.screen);
    prev = lnv_x11c_trap_begin_(api);
    cmap = ov->create_colormap(dpy, root, vi.visual, LNV_X11_ALLOC_NONE_);
    if (cmap == 0ul) {
        (void)lnv_x11c_trap_end_(api, dpy, prev);
        return false;
    }
    memset(&attr, 0, sizeof(attr));
    attr.background_pixel = 0ul;
    attr.border_pixel = 0ul;
    attr.colormap = cmap;
    win = api->create_window(dpy, root, 0, 0,
                             (unsigned int)(width > 0 ? width : 1),
                             (unsigned int)(height > 0 ? height : 1),
                             0u, 32, LNV_X11_INPUT_OUTPUT_, vi.visual,
                             LNV_X11_CW_BACK_PIXEL_ | LNV_X11_CW_BORDER_PIXEL_ | LNV_X11_CW_COLORMAP_,
                             &attr);
    if (win != 0ul) {
        lnv_x11_init_argb32_wm_props_(api, dpy, win, win_flags);
    }
    err = lnv_x11c_trap_end_(api, dpy, prev);
    if (err || win == 0ul) {
        prev = lnv_x11c_trap_begin_(api);
        if (win != 0ul) (void)api->destroy_window(dpy, win);
        (void)ov->free_colormap(dpy, cmap);
        (void)lnv_x11c_trap_end_(api, dpy, prev);
        return false;
    }
    if (out_dpy != NULL) *out_dpy = dpy;
    if (out_win != NULL) *out_win = (unsigned long)win;
    if (out_cmap != NULL) *out_cmap = cmap;
    return true;
}

void lnv_x11_destroy_argb32_window_(void *dpy, unsigned long win, unsigned long cmap)
{
    const LnvX11CApi_ *api = lnv_x11c_api_();
    const LnvX11OvX11Api_ *ov = lnv_x11_ov_api_();
    LnvX11ErrorHandlerFn_ prev;
    if (api == NULL || ov == NULL || dpy == NULL) return;
    prev = lnv_x11c_trap_begin_(api);
    if (win != 0ul) (void)api->destroy_window(dpy, (LnvX11Xid_)win);
    if (cmap != 0ul) (void)ov->free_colormap(dpy, cmap);
    (void)api->flush(dpy);
    (void)lnv_x11c_trap_end_(api, dpy, prev);
}

bool lnv_x11_has_shape_ext_(void)
{
    const LnvX11ShapeApi_ *sapi;
    void *dpy;
    int ev_base = 0, err_base = 0;
    if (!lnv_x11c_is_x11_driver_()) return false;
    sapi = lnv_x11_shape_api_();
    dpy = lnv_x11c_sdl_display_();
    if (sapi == NULL || dpy == NULL) return false;
    return sapi->query_extension(dpy, &ev_base, &err_base) != 0;
}

bool lnv_x11_window_has_depth32_(const LnvPlatformWindow *w)
{
    const LnvX11CApi_ *api = lnv_x11c_api_();
    void *dpy = lnv_x11c_sdl_display_();
    LnvX11Xid_ xwin = lnv_x11_win_xid_(w);
    LnvX11CWinAttr_ wa;
    LnvX11ErrorHandlerFn_ prev;
    bool err;
    int rc;
    if (api == NULL || dpy == NULL || xwin == 0ul) return false;
    memset(&wa, 0, sizeof(wa));
    prev = lnv_x11c_trap_begin_(api);
    rc = api->get_window_attributes(dpy, xwin, &wa);
    err = lnv_x11c_trap_end_(api, dpy, prev);
    return !err && rc != 0 && wa.depth == 32;
}

LnvResult lnv_x11_window_set_click_through_(LnvPlatform *p, LnvPlatformWindow *w, bool enabled)
{
    const LnvX11CApi_ *api = lnv_x11c_api_();
    const LnvX11ShapeApi_ *sapi = lnv_x11_shape_api_();
    void *dpy = lnv_x11c_sdl_display_();
    LnvX11Xid_ xwin = lnv_x11_win_xid_(w);
    int ev_base = 0, err_base = 0;
    LnvX11ErrorHandlerFn_ prev;
    bool err;

    if (api == NULL || sapi == NULL || dpy == NULL || sapi->query_extension(dpy, &ev_base, &err_base) == 0) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_click_through: X11 SHAPE extension unavailable");
    }
    if (xwin == 0ul) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_window_set_click_through: window has no X11 handle");
    }
    prev = lnv_x11c_trap_begin_(api);
    if (enabled) {
        sapi->combine_rectangles(dpy, xwin, LNV_X11_SHAPE_INPUT_, 0, 0, NULL, 0,
                                 LNV_X11_SHAPE_SET_, LNV_X11_SHAPE_UNSORTED_);
    } else {
        /* Passing None resets ShapeInput back to the default bounding rectangle, preserving CUSTOM_CHROME hit-tests. */
        sapi->combine_mask(dpy, xwin, LNV_X11_SHAPE_INPUT_, 0, 0, 0ul, LNV_X11_SHAPE_SET_);
    }
    (void)api->flush(dpy);
    err = lnv_x11c_trap_end_(api, dpy, prev);
    if (err) {
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_window_set_click_through: XShape request failed");
    }
    return LNV_OK;
}

LnvResult lnv_x11_window_set_opacity_(LnvPlatform *p, LnvPlatformWindow *w, float opacity)
{
    SDL_Window *sdl_win = (w != NULL) ? (SDL_Window *)lnv_sdl_window_handle_(w) : NULL;
    const LnvX11CApi_ *api = lnv_x11c_api_();
    void *dpy = lnv_x11c_sdl_display_();
    if (!lnv_x11_has_compositor_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_opacity: no X11 compositing manager running");
    }
    if (sdl_win == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_window_set_opacity: window has no X11 handle");
    }
    if (!SDL_SetWindowOpacity(sdl_win, opacity)) {
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_window_set_opacity: SDL_SetWindowOpacity failed");
    }
    if (api != NULL && dpy != NULL) (void)api->flush(dpy);
    return LNV_OK;
}

static unsigned long lnv_x11_pack_chan_(uint8_t v, unsigned long mask)
{
    unsigned long m = mask;
    unsigned shift = 0u, bits = 0u;
    unsigned long maxv;
    if (mask == 0ul) return 0ul;
    while ((m & 1ul) == 0ul) { m >>= 1; ++shift; }
    while ((m & 1ul) != 0ul) { m >>= 1; ++bits; }
    maxv = bits >= 32u ? 0xFFFFFFFFul : ((1ul << bits) - 1ul);
    return ((((unsigned long)v * maxv + 127ul) / 255ul) << shift) & mask;
}

unsigned long lnv_x11_bg_pixel_(int depth, unsigned long rmask, unsigned long gmask,
                                unsigned long bmask, LnvColor8 color)
{
    unsigned long amask = (depth == 32) ? (0xFFFFFFFFul & ~(rmask | gmask | bmask)) : 0ul;
    return lnv_x11_pack_chan_(255u, amask) |
           lnv_x11_pack_chan_(color.r, rmask) |
           lnv_x11_pack_chan_(color.g, gmask) |
           lnv_x11_pack_chan_(color.b, bmask);
}

LnvResult lnv_x11_window_set_background_(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color)
{
    const LnvX11CApi_ *api = lnv_x11c_api_();
    const LnvX11OvX11Api_ *ov = lnv_x11_ov_api_();
    void *dpy = lnv_x11c_sdl_display_();
    LnvX11Xid_ xwin = lnv_x11_win_xid_(w);
    LnvX11CWinAttr_ wa;
    LnvX11VisualInfo_ tmpl;
    LnvX11VisualInfo_ *vi = NULL;
    int n = 0;
    unsigned long pixel;
    LnvX11ErrorHandlerFn_ prev;
    bool err;

    if (api == NULL || ov == NULL || dpy == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_background: X11 library unavailable");
    }
    if (xwin == 0ul) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_window_set_background: window has no X11 handle");
    }
    /* RFC-0003 Rev 2 & platform.h: TRANSPARENT windows show what is behind them; keep transparent 0. */
    if ((w->flags & LNV_PLATFORM_WINDOW_TRANSPARENT) != 0u) {
        return LNV_OK;
    }
    prev = lnv_x11c_trap_begin_(api);
    if (color.a == 0u) {
        /* Restore SDL-created X11 windows to their initial background_pixmap = None without clearing. */
        (void)ov->set_window_background_pixmap(dpy, xwin, 0ul);
        (void)api->flush(dpy);
        err = lnv_x11c_trap_end_(api, dpy, prev);
        if (err) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_window_set_background: XSetWindowBackgroundPixmap failed");
        }
        return LNV_OK;
    }
    memset(&wa, 0, sizeof(wa));
    if (api->get_window_attributes(dpy, xwin, &wa) == 0 || wa.visual == NULL) {
        (void)lnv_x11c_trap_end_(api, dpy, prev);
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_window_set_background: XGetWindowAttributes failed");
    }
    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.visualid = ov->visual_id_from_visual(wa.visual);
    vi = ov->get_visual_info(dpy, LNV_X11_VIS_ID_MASK_, &tmpl, &n);
    if (vi == NULL || n <= 0) {
        if (vi != NULL) (void)api->xfree(vi);
        (void)lnv_x11c_trap_end_(api, dpy, prev);
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_window_set_background: XGetVisualInfo failed");
    }
    pixel = lnv_x11_bg_pixel_(vi[0].depth, vi[0].red_mask, vi[0].green_mask, vi[0].blue_mask, color);
    (void)api->xfree(vi);
    /* Only update the background_pixel attribute; do not XClearWindow so drawn content never flashes. */
    (void)ov->set_window_background(dpy, xwin, pixel);
    (void)api->flush(dpy);
    err = lnv_x11c_trap_end_(api, dpy, prev);
    if (err) {
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_window_set_background: XSetWindowBackground failed");
    }
    return LNV_OK;
}

void lnv_x11_window_set_no_activate_hints_(const LnvPlatformWindow *w)
{
    const LnvX11CApi_ *api = lnv_x11c_api_();
    void *dpy = lnv_x11c_sdl_display_();
    LnvX11Xid_ xwin = lnv_x11_win_xid_(w);
    LnvX11CAtom_ a_wm_hints, a_user_time;
    long hints[9];
    long zero = 0L;
    LnvX11ErrorHandlerFn_ prev;
    if (api == NULL || dpy == NULL || xwin == 0ul) return;
    a_wm_hints = api->intern_atom(dpy, "WM_HINTS", 0);
    a_user_time = api->intern_atom(dpy, "_NET_WM_USER_TIME", 0);
    memset(hints, 0, sizeof(hints));
    /* ICCCM WM_HINTS: InputHint (1) with input = False tells WMs not to focus on click/map,
     * and EWMH _NET_WM_USER_TIME = 0 asks WMs not to focus on initial show (also covers external
     * 32-bit ARGB windows where SDL's X11_CreateWindow does not write WM_HINTS). */
    prev = lnv_x11c_trap_begin_(api);
    if (a_wm_hints != 0ul) {
        LnvX11CAtom_ at = 0ul;
        int af = 0;
        unsigned long nitems = 0ul, after = 0ul;
        unsigned char *raw = NULL;
        if (api->get_window_property(dpy, xwin, a_wm_hints, 0L, 9L, 0, a_wm_hints,
                                     &at, &af, &nitems, &after, &raw) == 0 && raw != NULL) {
            if (af == 32 && nitems > 0ul) {
                unsigned long n = nitems < 9ul ? nitems : 9ul;
                memcpy(hints, raw, (size_t)n * sizeof(long));
            }
            (void)api->xfree(raw);
        }
        hints[0] |= 1L; /* InputHint */
        hints[1] = 0L;  /* input = False */
        (void)api->change_property(dpy, xwin, a_wm_hints, a_wm_hints, 32,
                                   LNV_X11C_PROP_REPLACE_, (const unsigned char *)hints, 9);
    }
    if (a_user_time != 0ul) {
        (void)api->change_property(dpy, xwin, a_user_time, LNV_X11_XA_CARDINAL_, 32,
                                   LNV_X11C_PROP_REPLACE_, (const unsigned char *)&zero, 1);
    }
    (void)api->flush(dpy);
    (void)lnv_x11c_trap_end_(api, dpy, prev);
}

void lnv_x11_window_before_show_no_activate_(const LnvPlatformWindow *w,
                                             unsigned long *out_prev_focus,
                                             int *out_prev_revert)
{
    const LnvX11OvX11Api_ *ov = lnv_x11_ov_api_();
    void *dpy = lnv_x11c_sdl_display_();
    if (out_prev_focus != NULL) *out_prev_focus = 0ul;
    if (out_prev_revert != NULL) *out_prev_revert = 0;
    lnv_x11_window_set_no_activate_hints_(w);
    if (ov != NULL && dpy != NULL && out_prev_focus != NULL && out_prev_revert != NULL) {
        LnvX11Xid_ f = 0ul;
        int r = 0;
        (void)ov->get_input_focus(dpy, &f, &r);
        *out_prev_focus = (unsigned long)f;
        *out_prev_revert = r;
    }
}

void lnv_x11_window_after_show_no_activate_(const LnvPlatformWindow *w,
                                            unsigned long prev_focus,
                                            int prev_revert)
{
    const LnvX11CApi_ *api = lnv_x11c_api_();
    const LnvX11OvX11Api_ *ov = lnv_x11_ov_api_();
    void *dpy = lnv_x11c_sdl_display_();
    LnvX11Xid_ xwin = lnv_x11_win_xid_(w);
    LnvX11Xid_ cur_focus = 0ul;
    int cur_revert = 0;
    if (api == NULL || ov == NULL || dpy == NULL || xwin == 0ul) return;
    /* Without an EWMH WM (e.g. Xvfb), SDL3's X11_ShowWindow unconditionally calls XSetInputFocus(xwin).
     * Restore the prior focus window when our NO_ACTIVATE window stole it. */
    (void)ov->get_input_focus(dpy, &cur_focus, &cur_revert);
    if (cur_focus == xwin && prev_focus != (unsigned long)xwin) {
        LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(api);
        (void)ov->set_input_focus(dpy, (LnvX11Xid_)prev_focus, prev_revert, LNV_X11C_CURRENT_TIME_);
        (void)api->flush(dpy);
        (void)lnv_x11c_trap_end_(api, dpy, prev);
    }
}

/* Extracts the optional freedesktop startup-notification _TIME<uint32> timestamp from a startup ID. */
static unsigned long lnv_x11_parse_startup_time_(const char *token)
{
    const char *p = token;
    const char *last = NULL;
    unsigned long val = 0ul;
    bool any = false;
    if (token == NULL) return LNV_X11C_CURRENT_TIME_;
    while ((p = strstr(p, "_TIME")) != NULL) {
        last = p + 5;
        p += 5;
    }
    if (last == NULL) return LNV_X11C_CURRENT_TIME_;
    while (*last >= '0' && *last <= '9') {
        unsigned long d = (unsigned long)(*last - '0');
        if (val > (0xFFFFFFFFul - d) / 10ul) return LNV_X11C_CURRENT_TIME_;
        val = val * 10ul + d;
        any = true;
        last++;
    }
    if (!any) return LNV_X11C_CURRENT_TIME_;
    return val;
}

static void lnv_x11_send_startup_remove_(const LnvX11CApi_ *api, void *dpy, LnvX11Xid_ root,
                                         LnvX11Xid_ xwin, const char *token)
{
    char msg[600];
    size_t len = 0u, pos = 0u;
    const char *p;
    LnvX11CAtom_ a_begin, a_info;

    a_begin = api->intern_atom(dpy, "_NET_STARTUP_INFO_BEGIN", 0);
    a_info = api->intern_atom(dpy, "_NET_STARTUP_INFO", 0);
    if (a_begin == 0ul || a_info == 0ul) return;

    memcpy(msg, "remove: ID=\"", 12u);
    len = 12u;
    for (p = token; *p != '\0' && len + 4u < sizeof(msg); ++p) {
        if (*p == '"' || *p == '\\') msg[len++] = '\\';
        msg[len++] = *p;
    }
    msg[len++] = '"';
    msg[len++] = '\0';

    while (pos < len) {
        LnvX11CEvent_ ev;
        size_t chunk = len - pos;
        if (chunk > 20u) chunk = 20u;
        memset(&ev, 0, sizeof(ev));
        ev.xclient.type = LNV_X11C_CLIENT_MESSAGE_;
        ev.xclient.window = xwin;
        ev.xclient.message_type = (pos == 0u) ? a_begin : a_info;
        ev.xclient.format = 8;
        memcpy(ev.xclient.data.b, msg + pos, chunk);
        (void)api->send_event(dpy, root, 0, LNV_X11C_PROP_CHANGE_MASK_, &ev);
        pos += chunk;
    }
}

LnvResult lnv_x11_window_raise_(LnvPlatform *p, LnvPlatformWindow *w, const char *activation_token)
{
    SDL_Window *sdlWin = (w != NULL) ? (SDL_Window *)lnv_sdl_window_handle_(w) : NULL;
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_window_raise: dead window");
    }

    if (!SDL_RaiseWindow(sdlWin)) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_window_raise: SDL_RaiseWindow failed");
    }

    if ((w->flags & LNV_PLATFORM_WINDOW_NO_ACTIVATE) != 0u) {
        /* Explicit raise on a NO_ACTIVATE window grants keyboard focus (matching macOS/Windows RFC-0030 §4.3)
         * while leaving WM_HINTS.input = False so passive show/click still does not steal focus. */
        const LnvX11CApi_ *api = lnv_x11c_api_();
        const LnvX11OvX11Api_ *ov = lnv_x11_ov_api_();
        void *dpy = lnv_x11c_sdl_display_();
        LnvX11Xid_ xwin = lnv_x11_win_xid_(w);
        if (api != NULL && ov != NULL && dpy != NULL && xwin != 0ul) {
            LnvX11CWinAttr_ wa;
            LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(api);
            memset(&wa, 0, sizeof(wa));
            if (api->get_window_attributes(dpy, xwin, &wa) != 0 && wa.map_state == LNV_X11_IS_VIEWABLE_) {
                (void)ov->set_input_focus(dpy, xwin, LNV_X11_REVERT_TO_PARENT_, LNV_X11C_CURRENT_TIME_);
                (void)api->flush(dpy);
            }
            (void)lnv_x11c_trap_end_(api, dpy, prev);
        }
    }

    if (activation_token != NULL && activation_token[0] != '\0') {
        const LnvX11CApi_ *api = lnv_x11c_api_();
        void *dpy = lnv_x11c_sdl_display_();
        LnvX11Xid_ xwin = (LnvX11Xid_)SDL_GetNumberProperty(SDL_GetWindowProperties(sdlWin),
                                                           SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
        const char *env = getenv("DESKTOP_STARTUP_ID");
        if (env != NULL && strcmp(env, activation_token) == 0) {
            (void)unsetenv("DESKTOP_STARTUP_ID");
        }
        if (api != NULL && dpy != NULL && xwin != 0ul) {
            LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(api);
            LnvX11Xid_ root = api->root_window(dpy, api->default_screen(dpy));
            LnvX11CAtom_ a_startup_id = api->intern_atom(dpy, "_NET_STARTUP_ID", 0);
            LnvX11CAtom_ a_utf8 = api->intern_atom(dpy, "UTF8_STRING", 0);
            LnvX11CAtom_ a_active = api->intern_atom(dpy, "_NET_ACTIVE_WINDOW", 0);
            unsigned long ts = lnv_x11_parse_startup_time_(activation_token);

            if (a_startup_id != 0ul && a_utf8 != 0ul) {
                (void)api->change_property(dpy, xwin, a_startup_id, a_utf8, 8, LNV_X11C_PROP_REPLACE_,
                                           (const unsigned char *)activation_token,
                                           (int)strlen(activation_token));
            }
            if (a_active != 0ul && root != 0ul) {
                LnvX11CEvent_ ev;
                memset(&ev, 0, sizeof(ev));
                ev.xclient.type = LNV_X11C_CLIENT_MESSAGE_;
                ev.xclient.window = xwin;
                ev.xclient.message_type = a_active;
                ev.xclient.format = 32;
                ev.xclient.data.l[0] = 1L; /* source indication: normal application */
                ev.xclient.data.l[1] = (long)ts;
                ev.xclient.data.l[2] = 0L;
                (void)api->send_event(dpy, root, 0,
                                      LNV_X11_SUBSTRUCT_REDIRECT_MASK_ | LNV_X11_SUBSTRUCT_NOTIFY_MASK_,
                                      &ev);
            }
            if (root != 0ul) {
                lnv_x11_send_startup_remove_(api, dpy, root, xwin, activation_token);
            }
            (void)api->flush(dpy);
            (void)lnv_x11c_trap_end_(api, dpy, prev);
        }
    }
    return LNV_OK;
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
