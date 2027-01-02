/*
 * Lunivect GPU - GLX 1.4 Desktop OpenGL 3.3 Core offscreen context fallback for Linux X11 (ADR-0020 §2.2).
 * SPDX-License-Identifier: MIT
 *
 * Dynamically loads libGL.so.1 and libX11.so.6 via dlopen (zero link-time dependency).
 */
#include "gles3_gl_defs.h"

#if defined(LNV_PLATFORM_LINUX)

#include <dlfcn.h>
#include <pthread.h>
#include <stddef.h>
#include <string.h>

typedef void *LnvXDisplay;
typedef unsigned long LnvXID;
typedef void *LnvGLXFBConfig;
typedef void *LnvGLXContext;

#define LNV_GLX_RENDER_TYPE                  0x8011
#define LNV_GLX_DRAWABLE_TYPE                0x8010
#define LNV_GLX_WINDOW_BIT                   0x00000001
#define LNV_GLX_PBUFFER_BIT                  0x00000004
#define LNV_GLX_RGBA_BIT                     0x00000001
#define LNV_GLX_DOUBLEBUFFER                 5
#define LNV_GLX_RED_SIZE                     8
#define LNV_GLX_GREEN_SIZE                   9
#define LNV_GLX_BLUE_SIZE                    10
#define LNV_GLX_ALPHA_SIZE                   11
#define LNV_GLX_WIDTH                        0x801D
#define LNV_GLX_HEIGHT                       0x801E
#define LNV_GLX_PBUFFER_WIDTH                0x8041
#define LNV_GLX_PBUFFER_HEIGHT               0x8040
#define LNV_GLX_FRAMEBUFFER_SRGB_CAPABLE_ARB 0x20B2
#define LNV_GLX_CONTEXT_MAJOR_VERSION_ARB    0x2091
#define LNV_GLX_CONTEXT_MINOR_VERSION_ARB    0x2092
#define LNV_GLX_CONTEXT_FLAGS_ARB            0x2094
#define LNV_GLX_CONTEXT_PROFILE_MASK_ARB     0x9126
#define LNV_GLX_CONTEXT_CORE_PROFILE_BIT_ARB 0x00000001
#define LNV_GLX_CONTEXT_ROBUST_ACCESS_BIT_ARB 0x00000004
#define LNV_GLX_CONTEXT_RESET_NOTIFICATION_STRATEGY_ARB 0x8256
#define LNV_GLX_LOSE_CONTEXT_ON_RESET_ARB    0x8252

typedef LnvXDisplay (*PfnXOpenDisplay)(const char *name);
typedef int (*PfnXCloseDisplay)(LnvXDisplay dpy);
typedef int (*PfnXDefaultScreen)(LnvXDisplay dpy);
typedef int (*PfnXFree)(void *data);
typedef int (*PfnXGetGeometry)(LnvXDisplay dpy, LnvXID d, LnvXID *root_ret, int *x_ret, int *y_ret,
                               unsigned int *w_ret, unsigned int *h_ret, unsigned int *bw_ret, unsigned int *depth_ret);
typedef LnvGLXFBConfig *(*PfnGlxChooseFBConfig)(LnvXDisplay dpy, int screen, const int *attrib_list, int *nelements);
typedef LnvXID (*PfnGlxCreatePbuffer)(LnvXDisplay dpy, LnvGLXFBConfig config, const int *attrib_list);
typedef void (*PfnGlxDestroyPbuffer)(LnvXDisplay dpy, LnvXID pbuf);
typedef LnvXID (*PfnGlxCreateWindow)(LnvXDisplay dpy, LnvGLXFBConfig config, LnvXID win, const int *attrib_list);
typedef void (*PfnGlxDestroyWindow)(LnvXDisplay dpy, LnvXID glx_win);
typedef LnvGLXContext (*PfnGlxCreateContextAttribsARB)(LnvXDisplay dpy, LnvGLXFBConfig config,
                                                       LnvGLXContext share, int direct, const int *attrib_list);
typedef void (*PfnGlxDestroyContext)(LnvXDisplay dpy, LnvGLXContext ctx);
typedef int (*PfnXErrorHandler)(LnvXDisplay dpy, void *error_event);
typedef PfnXErrorHandler (*PfnXSetErrorHandler)(PfnXErrorHandler handler);
typedef int (*PfnXSync)(LnvXDisplay dpy, int discard);
typedef LnvGLXContext (*PfnGlxGetCurrentContext)(void);
typedef LnvXID (*PfnGlxGetCurrentDrawable)(void);
typedef const char *(*PfnGlxQueryExtensionsString)(LnvXDisplay dpy, int screen);
typedef void (*PfnGlxQueryDrawable)(LnvXDisplay dpy, LnvXID draw, int attribute, unsigned int *value);
typedef int (*PfnGlxMakeContextCurrent)(LnvXDisplay dpy, LnvXID draw, LnvXID read, LnvGLXContext ctx);
typedef void (*PfnGlxSwapBuffers)(LnvXDisplay dpy, LnvXID drawable);
typedef void (*PfnGlxSwapIntervalEXT)(LnvXDisplay dpy, LnvXID drawable, int interval);
typedef int (*PfnGlxSwapIntervalMESA)(unsigned int interval);
typedef int (*PfnGlxSwapIntervalSGI)(int interval);
typedef void *(*PfnGlxGetProcAddress)(const unsigned char *procName);

static bool gles3_glx_has_ext_(const char *exts, const char *needle)
{
    size_t nlen;
    const char *p;
    if (exts == NULL || needle == NULL) return false;
    nlen = strlen(needle);
    p = exts;
    while ((p = strstr(p, needle)) != NULL) {
        bool left_ok = (p == exts || p[-1] == ' ');
        bool right_ok = (p[nlen] == '\0' || p[nlen] == ' ');
        if (left_ok && right_ok) return true;
        p += nlen;
    }
    return false;
}

static pthread_mutex_t g_glx_xerr_mu_ = PTHREAD_MUTEX_INITIALIZER;
static LnvAtomicPtr g_glx_xerr_dpy_;
static LnvAtomicPtr g_glx_xerr_prev_;
static volatile int g_glx_xerr_seen_ = 0;
static volatile unsigned char g_glx_xerr_code_ = 0u;
static volatile unsigned char g_glx_xerr_req_ = 0u;
static volatile unsigned char g_glx_xerr_min_ = 0u;

static int gles3_glx_xerr_handler_(LnvXDisplay dpy, void *ev)
{
    /* Layout of XErrorEvent: int type; Display*; XID resourceid; unsigned long serial;
     * unsigned char error_code; unsigned char request_code; unsigned char minor_code; */
    typedef struct LnvXErrHdr_ {
        int type;
        void *display;
        unsigned long resourceid;
        unsigned long serial;
        unsigned char error_code;
        unsigned char request_code;
        unsigned char minor_code;
    } LnvXErrHdr_;
    const LnvXErrHdr_ *e = (const LnvXErrHdr_ *)ev;
    LnvXDisplay own_dpy = (LnvXDisplay)lnv_atomic_load_ptr(&g_glx_xerr_dpy_, LNV_ORDER_ACQUIRE);
    LnvXDisplay err_dpy = (e != NULL && e->display != NULL) ? e->display : dpy;
    if (own_dpy != NULL && err_dpy == own_dpy) {
        g_glx_xerr_seen_ = 1;
        if (e != NULL) {
            g_glx_xerr_code_ = e->error_code;
            g_glx_xerr_req_ = e->request_code;
            g_glx_xerr_min_ = e->minor_code;
        }
        return 0;
    }
    {
        void *raw_prev = lnv_atomic_load_ptr(&g_glx_xerr_prev_, LNV_ORDER_ACQUIRE);
        if (raw_prev != NULL) {
            PfnXErrorHandler prev = NULL;
            memcpy(&prev, &raw_prev, sizeof(prev));
            return prev(dpy, ev);
        }
    }
    return 0;
}

typedef struct LnvGlxXerrInfo_ {
    int seen;
    unsigned char code;
    unsigned char req;
    unsigned char min;
} LnvGlxXerrInfo_;

static PfnXErrorHandler gles3_glx_xerr_begin_(PfnXSetErrorHandler set_fn, LnvXDisplay dpy)
{
    PfnXErrorHandler prev_handler;
    void *raw_prev = NULL;
    pthread_mutex_lock(&g_glx_xerr_mu_);
    g_glx_xerr_seen_ = 0;
    g_glx_xerr_code_ = 0u;
    g_glx_xerr_req_ = 0u;
    g_glx_xerr_min_ = 0u;
    /* Clear any stale handler pointer from an earlier call before exposing our display (40#8). */
    lnv_atomic_store_ptr(&g_glx_xerr_prev_, NULL, LNV_ORDER_RELEASE);
    lnv_atomic_store_ptr(&g_glx_xerr_dpy_, dpy, LNV_ORDER_RELEASE);
    prev_handler = set_fn(gles3_glx_xerr_handler_);
    memcpy(&raw_prev, &prev_handler, sizeof(raw_prev));
    lnv_atomic_store_ptr(&g_glx_xerr_prev_, raw_prev, LNV_ORDER_RELEASE);
    return prev_handler;
}

static void gles3_glx_xerr_end_(PfnXSetErrorHandler set_fn, PfnXErrorHandler prev_handler,
                                LnvGlxXerrInfo_ *out_info)
{
    lnv_atomic_store_ptr(&g_glx_xerr_dpy_, NULL, LNV_ORDER_RELEASE);
    (void)set_fn(prev_handler);
    if (out_info != NULL) {
        out_info->seen = g_glx_xerr_seen_;
        out_info->code = g_glx_xerr_code_;
        out_info->req = g_glx_xerr_req_;
        out_info->min = g_glx_xerr_min_;
    }
    lnv_atomic_store_ptr(&g_glx_xerr_prev_, NULL, LNV_ORDER_RELEASE);
    pthread_mutex_unlock(&g_glx_xerr_mu_);
}

static int g_glx_fwd_test_calls_ = 0;
static LnvXDisplay g_glx_fwd_test_dpy_ = NULL;
static int gles3_glx_fwd_test_prev_(LnvXDisplay dpy, void *ev)
{
    (void)ev;
    g_glx_fwd_test_calls_++;
    g_glx_fwd_test_dpy_ = dpy;
    return 42;
}
static PfnXErrorHandler gles3_glx_fwd_test_set_(PfnXErrorHandler h)
{
    (void)h;
    return gles3_glx_fwd_test_prev_;
}
bool lnv_gles3_glx_test_xerr_forwarding_(void)
{
    typedef struct LnvXErrHdr_ {
        int type;
        void *display;
        unsigned long resourceid;
        unsigned long serial;
        unsigned char error_code;
        unsigned char request_code;
        unsigned char minor_code;
    } LnvXErrHdr_;
    int sentinel_own = 0, sentinel_other = 0;
    LnvXErrHdr_ ev;
    PfnXErrorHandler prev;
    int rc_other, rc_own;
    int seen_after_other, seen_after_own;

    g_glx_fwd_test_calls_ = 0;
    g_glx_fwd_test_dpy_ = NULL;
    prev = gles3_glx_xerr_begin_(gles3_glx_fwd_test_set_, &sentinel_own);

    memset(&ev, 0, sizeof(ev));
    ev.display = &sentinel_other;
    ev.error_code = 3u;
    rc_other = gles3_glx_xerr_handler_(&sentinel_other, &ev);
    seen_after_other = g_glx_xerr_seen_;

    ev.display = &sentinel_own;
    ev.error_code = 9u;
    rc_own = gles3_glx_xerr_handler_(&sentinel_own, &ev);
    seen_after_own = g_glx_xerr_seen_;

    {
        LnvGlxXerrInfo_ ei;
        memset(&ei, 0, sizeof(ei));
        gles3_glx_xerr_end_(gles3_glx_fwd_test_set_, prev, &ei);
        return (rc_other == 42 && g_glx_fwd_test_calls_ == 1 && g_glx_fwd_test_dpy_ == &sentinel_other &&
                seen_after_other == 0 && rc_own == 0 && seen_after_own == 1 && ei.seen == 1 && ei.code == 9u);
    }
}

typedef struct LnvXVisualInfo_ {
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
} LnvXVisualInfo_;
typedef struct LnvXWindowAttrs_ {
    int x, y;
    int width, height;
    int border_width;
    int depth;
    void *visual;
    unsigned char pad[256];
} LnvXWindowAttrs_;
typedef void *(*PfnXDefaultVisual)(void *dpy, int screen);
typedef unsigned long (*PfnXVisualIDFromVisual)(void *visual);
typedef int (*PfnXGetWindowAttributes)(void *dpy, LnvXID w, LnvXWindowAttrs_ *attrs);
typedef LnvXVisualInfo_ *(*PfnGlxGetVisualFromFBConfig)(void *dpy, LnvGLXFBConfig config);

typedef struct LnvGlGlxCtx_ {
    LnvGlPlatformCtx_ base;
    const LnvAllocator *alloc;
    void *lib_gl;
    void *lib_x11;
    LnvXDisplay dpy;
    int screen;
    LnvGLXFBConfig fbc;
    unsigned long fbc_vid;
    LnvXID pbuf;
    LnvGLXContext glx_ctx;
    PfnXCloseDisplay XCloseDisplay;
    PfnXFree XFree;
    PfnXSetErrorHandler XSetErrorHandler;
    PfnXSync XSync;
    PfnXGetGeometry XGetGeometry;
    PfnXGetWindowAttributes XGetWindowAttributes;
    PfnXVisualIDFromVisual XVisualIDFromVisual;
    PfnGlxChooseFBConfig glXChooseFBConfig;
    PfnGlxGetVisualFromFBConfig glXGetVisualFromFBConfig;
    PfnGlxDestroyPbuffer glXDestroyPbuffer;
    PfnGlxCreateWindow glXCreateWindow;
    PfnGlxDestroyWindow glXDestroyWindow;
    PfnGlxDestroyContext glXDestroyContext;
    PfnGlxMakeContextCurrent glXMakeContextCurrent;
    PfnGlxGetCurrentContext glXGetCurrentContext;
    PfnGlxGetCurrentDrawable glXGetCurrentDrawable;
    PfnGlxQueryDrawable glXQueryDrawable;
    PfnGlxSwapBuffers glXSwapBuffers;
    PfnGlxSwapIntervalEXT glXSwapIntervalEXT;
    PfnGlxSwapIntervalMESA glXSwapIntervalMESA;
    PfnGlxSwapIntervalSGI glXSwapIntervalSGI;
    PfnGlxGetProcAddress glXGetProcAddress;
} LnvGlGlxCtx_;

typedef struct LnvGlGlxSc_ {
    LnvXID xwin;
    LnvXID glx_win;
    uint32_t width;
    uint32_t height;
} LnvGlGlxSc_;

static LnvResult gles3_glx_sc_create_(LnvGlPlatformCtx_ *base, LnvContext *ctx, const LnvNativeSurface *surface,
                                      uint32_t width, uint32_t height, bool srgb, bool premul, void **out_sc)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    LnvGlGlxSc_ *sc;
    LnvXID xwin;
    LnvXID glx_win = 0ul;
    LnvXID draw;
    int bind_ok = 0;
    int xerr = 0;
    PfnXErrorHandler prev_handler;
    *out_sc = NULL;
    if (surface == NULL || surface->kind != LNV_NATIVE_SURFACE_XLIB || surface->window_id == 0u ||
        c->glXSwapBuffers == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX swapchain requires XLIB Window surface");
    }
    if (srgb && !c->base.has_srgb_swapchain) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 GLX swapchain: FBConfig/driver lacks GLX_ARB_framebuffer_sRGB");
    }
    if (premul && !c->base.has_transparent_swapchain) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 GLX swapchain: driver has no 32-bit ARGB FBConfig");
    }
    xwin = (LnvXID)surface->window_id;

    /* Create a proper GLXWindow (GLX 1.3+) so Mesa llvmpipe preserves FBO 0 contents across pbuffer
     * context switches, and test-bind under an Xlib error guard so incompatible visuals return
     * LNV_ERR_UNSUPPORTED instead of triggering Xlib's default exit handler. */
    prev_handler = gles3_glx_xerr_begin_(c->XSetErrorHandler, c->dpy);
    /* Validate window existence before glXCreateWindow (Mesa leaks client state on BadWindow). */
    if (c->XGetGeometry != NULL) {
        LnvXID root = 0ul;
        int rx = 0, ry = 0;
        unsigned int gw = 0u, gh = 0u, bw = 0u, depth = 0u;
        if (c->XGetGeometry(c->dpy, xwin, &root, &rx, &ry, &gw, &gh, &bw, &depth) == 0 || g_glx_xerr_seen_ != 0) {
            xerr = 1;
        } else if (premul && depth != 32u) {
            gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, NULL);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 GLX swapchain: transparent swapchain requires 32-bit ARGB window (got depth %u)",
                                    depth);
        }
    }
    if (xerr == 0 && c->glXCreateWindow != NULL && c->fbc != NULL) {
        LnvGLXFBConfig win_fbc = c->fbc;
        /* Match the target window's actual X11 visual (e.g. SDL3 X11 may pick DirectColor 0x22
         * while DefaultVisual is TrueColor 0x21; KI-1000; or a 32-bit ARGB visual for RFC-0030). */
        if (c->XGetWindowAttributes != NULL && c->XVisualIDFromVisual != NULL &&
            c->glXChooseFBConfig != NULL && c->glXGetVisualFromFBConfig != NULL && c->XFree != NULL) {
            LnvXWindowAttrs_ wa;
            memset(&wa, 0, sizeof(wa));
            if (c->XGetWindowAttributes(c->dpy, xwin, &wa) != 0 && wa.visual != NULL) {
                unsigned long win_vid = c->XVisualIDFromVisual(wa.visual);
                if (premul && wa.depth != 32) {
                    gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, NULL);
                    return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                            "GLES3 GLX swapchain: transparent swapchain requires 32-bit ARGB window (got depth %d)",
                                            wa.depth);
                }
                if (win_vid != 0ul && (premul || win_vid != c->fbc_vid)) {
                    static const int k_fb_match_srgb[] = {
                        LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
                        LNV_GLX_DRAWABLE_TYPE, LNV_GLX_WINDOW_BIT,
                        LNV_GLX_DOUBLEBUFFER, 1,
                        LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8,
                        LNV_GLX_FRAMEBUFFER_SRGB_CAPABLE_ARB, 1,
                        0
                    };
                    static const int k_fb_match[] = {
                        LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
                        LNV_GLX_DRAWABLE_TYPE, LNV_GLX_WINDOW_BIT,
                        LNV_GLX_DOUBLEBUFFER, 1,
                        LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8,
                        0
                    };
                    static const int k_fb_match_srgb_alpha[] = {
                        LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
                        LNV_GLX_DRAWABLE_TYPE, LNV_GLX_WINDOW_BIT,
                        LNV_GLX_DOUBLEBUFFER, 1,
                        LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8, LNV_GLX_ALPHA_SIZE, 8,
                        LNV_GLX_FRAMEBUFFER_SRGB_CAPABLE_ARB, 1,
                        0
                    };
                    static const int k_fb_match_alpha[] = {
                        LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
                        LNV_GLX_DRAWABLE_TYPE, LNV_GLX_WINDOW_BIT,
                        LNV_GLX_DOUBLEBUFFER, 1,
                        LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8, LNV_GLX_ALPHA_SIZE, 8,
                        0
                    };
                    const int *match_attrs = premul ? (srgb ? k_fb_match_srgb_alpha : k_fb_match_alpha)
                                                    : (srgb ? k_fb_match_srgb : k_fb_match);
                    bool found_match = false;
                    int nf = 0, fi;
                    LnvGLXFBConfig *fl = c->glXChooseFBConfig(c->dpy, c->screen, match_attrs, &nf);
                    if (fl != NULL) {
                        for (fi = 0; fi < nf; ++fi) {
                            LnvXVisualInfo_ *vi = c->glXGetVisualFromFBConfig(c->dpy, fl[fi]);
                            if (vi != NULL) {
                                bool m = (vi->visualid == win_vid) && (!premul || vi->depth == 32);
                                c->XFree(vi);
                                if (m) {
                                    win_fbc = fl[fi];
                                    found_match = true;
                                    break;
                                }
                            }
                        }
                        c->XFree(fl);
                    }
                    if ((srgb || premul) && !found_match) {
                        gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, NULL);
                        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                                "GLES3 GLX swapchain: X11 visual 0x%lx lacks matching %sFBConfig",
                                                win_vid, premul ? "32-bit alpha-8 " : "sRGB ");
                    }
                }
            } else if (premul) {
                gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, NULL);
                return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                        "GLES3 GLX swapchain: failed to inspect X11 window visual for alpha swapchain");
            }
        } else if (premul) {
            gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, NULL);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 GLX swapchain: X11 visual query symbols unavailable");
        }
        glx_win = c->glXCreateWindow(c->dpy, win_fbc, xwin, NULL);
        c->XSync(c->dpy, 0);
        if (glx_win == 0ul || g_glx_xerr_seen_ != 0) {
            xerr = 1;
            if (glx_win != 0ul && c->glXDestroyWindow != NULL) {
                c->glXDestroyWindow(c->dpy, glx_win);
                c->XSync(c->dpy, 0);
            }
            glx_win = 0ul;
        }
    }
    draw = (glx_win != 0ul) ? glx_win : xwin;
    if (xerr == 0) {
        bind_ok = c->glXMakeContextCurrent(c->dpy, draw, draw, c->glx_ctx);
        c->XSync(c->dpy, 0);
        xerr = g_glx_xerr_seen_;
    }
    if (bind_ok && xerr == 0) {
        if (c->glXSwapIntervalEXT != NULL) {
            c->glXSwapIntervalEXT(c->dpy, draw, 1);
        } else if (c->glXSwapIntervalMESA != NULL) {
            (void)c->glXSwapIntervalMESA(1u);
        } else if (c->glXSwapIntervalSGI != NULL) {
            (void)c->glXSwapIntervalSGI(1);
        }
        c->XSync(c->dpy, 0);
        g_glx_xerr_seen_ = 0; /* VSync hint failure is benign on headless Xvfb */
    }
    (void)c->glXMakeContextCurrent(c->dpy, c->pbuf, c->pbuf, c->glx_ctx);
    c->XSync(c->dpy, 0);
    if ((!bind_ok || xerr != 0) && glx_win != 0ul && c->glXDestroyWindow != NULL) {
        c->glXDestroyWindow(c->dpy, glx_win);
        c->XSync(c->dpy, 0);
        glx_win = 0ul;
    }
    {
        LnvGlxXerrInfo_ ei;
        memset(&ei, 0, sizeof(ei));
        gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, &ei);

        if (!bind_ok || xerr != 0) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 GLX swapchain: X11 window visual incompatible with GLX context (bind=%d xerr=%d code=%u req=%u.%u win=0x%lx glx_win=0x%lx)",
                                    bind_ok ? 1 : 0, xerr, (unsigned)ei.code,
                                    (unsigned)ei.req, (unsigned)ei.min,
                                    (unsigned long)xwin, (unsigned long)glx_win);
        }
    }

    sc = (LnvGlGlxSc_ *)lnv_alloc(c->alloc, sizeof(*sc), LNV_ALIGNOF(LnvGlGlxSc_));
    if (sc == NULL) {
        if (glx_win != 0ul && c->glXDestroyWindow != NULL) {
            prev_handler = gles3_glx_xerr_begin_(c->XSetErrorHandler, c->dpy);
            c->glXDestroyWindow(c->dpy, glx_win);
            c->XSync(c->dpy, 0);
            gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, NULL);
        }
        return LNV_ERR_OUT_OF_MEMORY;
    }
    sc->xwin = xwin;
    sc->glx_win = glx_win;
    sc->width = width;
    sc->height = height;
    *out_sc = sc;
    return LNV_OK;
}

static void gles3_glx_sc_destroy_(LnvGlPlatformCtx_ *base, void *sc_ptr)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    LnvGlGlxSc_ *sc = (LnvGlGlxSc_ *)sc_ptr;
    if (sc == NULL) return;
    if (c->dpy != NULL) {
        if (c->glXMakeContextCurrent != NULL) {
            c->glXMakeContextCurrent(c->dpy, c->pbuf, c->pbuf, c->glx_ctx);
        }
        if (sc->glx_win != 0ul && c->glXDestroyWindow != NULL) {
            PfnXErrorHandler prev_handler;
            prev_handler = gles3_glx_xerr_begin_(c->XSetErrorHandler, c->dpy);
            c->glXDestroyWindow(c->dpy, sc->glx_win);
            c->XSync(c->dpy, 0);
            gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, NULL);
        }
    }
    lnv_free(c->alloc, sc, sizeof(*sc), LNV_ALIGNOF(LnvGlGlxSc_));
}

static LnvResult gles3_glx_sc_resize_(LnvGlPlatformCtx_ *base, void *sc_ptr, uint32_t width, uint32_t height)
{
    LnvGlGlxSc_ *sc = (LnvGlGlxSc_ *)sc_ptr;
    (void)base;
    if (sc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    sc->width = width;
    sc->height = height;
    return LNV_OK;
}

static bool gles3_glx_sc_query_size_(LnvGlPlatformCtx_ *base, void *sc_ptr, uint32_t *out_w, uint32_t *out_h)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    LnvGlGlxSc_ *sc = (LnvGlGlxSc_ *)sc_ptr;
    unsigned int w = 0u, h = 0u;
    LnvXID draw;
    PfnXErrorHandler prev_handler;
    if (c == NULL || sc == NULL) return false;
    draw = (sc->glx_win != 0ul) ? sc->glx_win : sc->xwin;
    prev_handler = gles3_glx_xerr_begin_(c->XSetErrorHandler, c->dpy);
    if (c->glXQueryDrawable != NULL) {
        c->glXQueryDrawable(c->dpy, draw, LNV_GLX_WIDTH, &w);
        c->glXQueryDrawable(c->dpy, draw, LNV_GLX_HEIGHT, &h);
        c->XSync(c->dpy, 0);
        if (g_glx_xerr_seen_ != 0) { w = 0u; h = 0u; g_glx_xerr_seen_ = 0; }
    }
    if ((w == 0u || h == 0u) && c->XGetGeometry != NULL) {
        LnvXID root = 0ul;
        int rx = 0, ry = 0;
        unsigned int bw = 0u, depth = 0u;
        if (c->XGetGeometry(c->dpy, sc->xwin, &root, &rx, &ry, &w, &h, &bw, &depth) == 0 || g_glx_xerr_seen_ != 0) {
            w = 0u;
            h = 0u;
        }
    }
    gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, NULL);
    if (w > 0u && h > 0u) {
        *out_w = (uint32_t)w;
        *out_h = (uint32_t)h;
        return true;
    }
    *out_w = sc->width;
    *out_h = sc->height;
    return true;
}

static LnvResult gles3_glx_sc_make_current_(LnvGlPlatformCtx_ *base, LnvContext *ctx, void *sc_ptr)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    LnvGlGlxSc_ *sc = (LnvGlGlxSc_ *)sc_ptr;
    LnvXID draw;
    int ok = 0, xerr = 0;
    PfnXErrorHandler prev_handler;
    if (c == NULL || sc == NULL || c->glXMakeContextCurrent == NULL) return LNV_ERR_INVALID_ARGUMENT;
    draw = (sc->glx_win != 0ul) ? sc->glx_win : sc->xwin;
    prev_handler = gles3_glx_xerr_begin_(c->XSetErrorHandler, c->dpy);
    ok = c->glXMakeContextCurrent(c->dpy, draw, draw, c->glx_ctx);
    c->XSync(c->dpy, 0);
    {
        LnvGlxXerrInfo_ ei;
        memset(&ei, 0, sizeof(ei));
        gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, &ei);
        xerr = ei.seen;
    }
    if (!ok || xerr != 0) {
        return lnv_context_fail(ctx, LNV_ERR_BUSY, "GLES3 GLX: glXMakeContextCurrent(window) failed");
    }
    return LNV_OK;
}

static LnvResult gles3_glx_sc_present_(LnvGlPlatformCtx_ *base, LnvContext *ctx, void *sc_ptr)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    LnvGlGlxSc_ *sc = (LnvGlGlxSc_ *)sc_ptr;
    LnvXID draw;
    int xerr = 0;
    PfnXErrorHandler prev_handler;
    if (c == NULL || sc == NULL || c->glXSwapBuffers == NULL) return LNV_ERR_INVALID_ARGUMENT;
    draw = (sc->glx_win != 0ul) ? sc->glx_win : sc->xwin;
    prev_handler = gles3_glx_xerr_begin_(c->XSetErrorHandler, c->dpy);
    c->glXSwapBuffers(c->dpy, draw);
    c->XSync(c->dpy, 0);
    {
        LnvGlxXerrInfo_ ei;
        memset(&ei, 0, sizeof(ei));
        gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, &ei);
        xerr = ei.seen;
    }
    if (xerr != 0) {
        return lnv_context_fail(ctx, LNV_ERR_BUSY, "GLES3 GLX: glXSwapBuffers X11 error");
    }
    return LNV_OK;
}

static void *gles3_glx_get_proc_(const char *name, void *user)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)user;
    void *p = NULL;
    if (c->glXGetProcAddress != NULL) p = c->glXGetProcAddress((const unsigned char *)name);
    if (p == NULL && c->lib_gl != NULL) p = dlsym(c->lib_gl, name);
    return p;
}

static bool gles3_glx_is_current_(LnvGlPlatformCtx_ *base)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    if (c == NULL || c->glx_ctx == NULL || c->glXGetCurrentContext == NULL) return false;
    if (c->glXGetCurrentContext() != c->glx_ctx) return false;
    if (c->glXGetCurrentDrawable != NULL && c->glXGetCurrentDrawable() != c->pbuf) return false;
    return true;
}

static bool gles3_glx_make_current_(LnvGlPlatformCtx_ *base)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    if (c == NULL || c->glXMakeContextCurrent == NULL) return false;
    return c->glXMakeContextCurrent(c->dpy, c->pbuf, c->pbuf, c->glx_ctx) != 0;
}

static void gles3_glx_destroy_(LnvGlPlatformCtx_ *base)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    const LnvAllocator *alloc;
    if (c == NULL) return;
    alloc = c->alloc;
    if (c->dpy != NULL) {
        /* Only unbind if our context is currently bound on this thread. */
        if (c->glx_ctx != NULL && c->glXGetCurrentContext != NULL &&
            c->glXGetCurrentContext() == c->glx_ctx && c->glXMakeContextCurrent != NULL) {
            c->glXMakeContextCurrent(c->dpy, 0ul, 0ul, NULL);
        }
        if (c->glx_ctx != NULL && c->glXDestroyContext != NULL) c->glXDestroyContext(c->dpy, c->glx_ctx);
        if (c->pbuf != 0ul && c->glXDestroyPbuffer != NULL) c->glXDestroyPbuffer(c->dpy, c->pbuf);
        if (c->XCloseDisplay != NULL) c->XCloseDisplay(c->dpy);
    }
    if (c->lib_gl != NULL) dlclose(c->lib_gl);
    if (c->lib_x11 != NULL) dlclose(c->lib_x11);
    lnv_free(alloc, c, sizeof(*c), LNV_ALIGNOF(LnvGlGlxCtx_));
}

static LnvGLXFBConfig gles3_glx_pick_fbconfig_(void *dpy, int screen,
                                               LnvGLXFBConfig *fbc, int nfbc,
                                               PfnXDefaultVisual p_def_vis,
                                               PfnXVisualIDFromVisual p_vis_id,
                                               PfnGlxGetVisualFromFBConfig p_get_vi,
                                               PfnXFree p_xfree,
                                               bool *out_matched_default)
{
    unsigned long def_vid = 0ul;
    int i;
    if (out_matched_default != NULL) *out_matched_default = false;
    if (p_def_vis != NULL && p_vis_id != NULL && p_get_vi != NULL) {
        void *vis = p_def_vis(dpy, screen);
        if (vis != NULL) def_vid = p_vis_id(vis);
    }
    if (def_vid != 0ul && p_get_vi != NULL) {
        for (i = 0; i < nfbc; ++i) {
            LnvXVisualInfo_ *vi = p_get_vi(dpy, fbc[i]);
            if (vi != NULL) {
                bool match = (vi->visualid == def_vid);
                p_xfree(vi);
                if (match) {
                    if (out_matched_default != NULL) *out_matched_default = true;
                    return fbc[i];
                }
            }
        }
    }
    return fbc[0];
}

LnvResult lnv_gles3_ctx_create_glx_(LnvContext *ctx, uint32_t device_flags, LnvGlPlatformCtx_ **out_ctx)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvGlGlxCtx_ *c;
    PfnXOpenDisplay p_xopen = NULL;
    PfnXDefaultScreen p_xscreen = NULL;
    PfnXDefaultVisual p_def_vis = NULL;
    PfnXVisualIDFromVisual p_vis_id = NULL;
    PfnXFree p_xfree = NULL;
    PfnGlxQueryExtensionsString p_query_exts = NULL;
    PfnGlxChooseFBConfig p_choose_fb = NULL;
    PfnGlxGetVisualFromFBConfig p_get_vi = NULL;
    PfnGlxCreatePbuffer p_create_pb = NULL;
    PfnGlxCreateContextAttribsARB p_create_attribs = NULL;
    const char *glx_exts = NULL;
    int screen = 0;
    LnvGLXFBConfig *fbc = NULL;
    LnvGLXFBConfig chosen_fbc = NULL;
    int nfbc = 0;
    int xerr = 0;
    LnvGlxXerrInfo_ create_ei;
    bool made_current = false;
    (void)device_flags;
    memset(&create_ei, 0, sizeof(create_ei));

    *out_ctx = NULL;
    c = (LnvGlGlxCtx_ *)lnv_alloc(alloc, sizeof(*c), LNV_ALIGNOF(LnvGlGlxCtx_));
    if (c == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(c, 0, sizeof(*c));
    c->alloc = alloc;
    c->base.is_es = false;
    c->base.get_proc = gles3_glx_get_proc_;
    c->base.get_proc_user = c;
    c->base.destroy = gles3_glx_destroy_;
    c->base.is_current = gles3_glx_is_current_;
    c->base.make_current = gles3_glx_make_current_;
    c->base.swapchain_create = gles3_glx_sc_create_;
    c->base.swapchain_destroy = gles3_glx_sc_destroy_;
    c->base.swapchain_resize = gles3_glx_sc_resize_;
    c->base.swapchain_query_size = gles3_glx_sc_query_size_;
    c->base.swapchain_make_current = gles3_glx_sc_make_current_;
    c->base.swapchain_present = gles3_glx_sc_present_;

    {
        int dl_flags = RTLD_NOW | RTLD_LOCAL
#if defined(RTLD_NODELETE)
                       | RTLD_NODELETE
#endif
            ;
        c->lib_x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
        c->lib_gl = dlopen("libGL.so.1", dl_flags);
    }
    if (c->lib_x11 == NULL || c->lib_gl == NULL) {
        gles3_glx_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: libX11.so.6 or libGL.so.1 unavailable");
    }

    {
        void *s;
        s = dlsym(c->lib_x11, "XOpenDisplay"); memcpy(&p_xopen, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XCloseDisplay"); memcpy(&c->XCloseDisplay, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XDefaultScreen"); memcpy(&p_xscreen, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XDefaultVisual"); memcpy(&p_def_vis, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XVisualIDFromVisual"); memcpy(&p_vis_id, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XFree"); memcpy(&p_xfree, &s, sizeof(s));
        c->XFree = p_xfree;
        s = dlsym(c->lib_x11, "XSetErrorHandler"); memcpy(&c->XSetErrorHandler, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XSync"); memcpy(&c->XSync, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XGetGeometry"); memcpy(&c->XGetGeometry, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XGetWindowAttributes"); memcpy(&c->XGetWindowAttributes, &s, sizeof(s));
        c->XVisualIDFromVisual = p_vis_id;
        s = dlsym(c->lib_gl, "glXQueryExtensionsString"); memcpy(&p_query_exts, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXChooseFBConfig"); memcpy(&p_choose_fb, &s, sizeof(s));
        c->glXChooseFBConfig = p_choose_fb;
        s = dlsym(c->lib_gl, "glXGetVisualFromFBConfig"); memcpy(&p_get_vi, &s, sizeof(s));
        c->glXGetVisualFromFBConfig = p_get_vi;
        s = dlsym(c->lib_gl, "glXCreatePbuffer"); memcpy(&p_create_pb, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXDestroyPbuffer"); memcpy(&c->glXDestroyPbuffer, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXCreateWindow"); memcpy(&c->glXCreateWindow, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXDestroyWindow"); memcpy(&c->glXDestroyWindow, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXDestroyContext"); memcpy(&c->glXDestroyContext, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXMakeContextCurrent"); memcpy(&c->glXMakeContextCurrent, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXGetCurrentContext"); memcpy(&c->glXGetCurrentContext, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXGetCurrentDrawable"); memcpy(&c->glXGetCurrentDrawable, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXQueryDrawable"); memcpy(&c->glXQueryDrawable, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXSwapBuffers"); memcpy(&c->glXSwapBuffers, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXGetProcAddressARB");
        if (s == NULL) s = dlsym(c->lib_gl, "glXGetProcAddress");
        memcpy(&c->glXGetProcAddress, &s, sizeof(s));
    }
    if (!p_xopen || !c->XCloseDisplay || !p_xscreen || !p_xfree || !c->XSetErrorHandler || !c->XSync ||
        !p_choose_fb || !p_create_pb || !c->glXDestroyPbuffer || !c->glXDestroyContext ||
        !c->glXMakeContextCurrent || !c->glXGetCurrentContext || !c->glXGetProcAddress) {
        gles3_glx_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: missing required GLX symbols");
    }

    c->dpy = p_xopen(NULL);
    if (c->dpy == NULL) {
        gles3_glx_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: XOpenDisplay(NULL) failed");
    }
    screen = p_xscreen(c->dpy);
    c->screen = screen;
    if (p_query_exts != NULL) glx_exts = p_query_exts(c->dpy, screen);

    {
        bool want_srgb = gles3_glx_has_ext_(glx_exts, "GLX_ARB_framebuffer_sRGB") ||
                         gles3_glx_has_ext_(glx_exts, "GLX_EXT_framebuffer_sRGB");
        static const int k_fb_win_srgb[] = {
            LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
            LNV_GLX_DRAWABLE_TYPE, LNV_GLX_WINDOW_BIT | LNV_GLX_PBUFFER_BIT,
            LNV_GLX_DOUBLEBUFFER, 1,
            LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8, LNV_GLX_ALPHA_SIZE, 8,
            LNV_GLX_FRAMEBUFFER_SRGB_CAPABLE_ARB, 1,
            0
        };
        static const int k_fb_win[] = {
            LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
            LNV_GLX_DRAWABLE_TYPE, LNV_GLX_WINDOW_BIT | LNV_GLX_PBUFFER_BIT,
            LNV_GLX_DOUBLEBUFFER, 1,
            LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8, LNV_GLX_ALPHA_SIZE, 8,
            0
        };
        static const int k_fb_pb[] = {
            LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
            LNV_GLX_DRAWABLE_TYPE, LNV_GLX_PBUFFER_BIT,
            LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8, LNV_GLX_ALPHA_SIZE, 8,
            0
        };
        if (want_srgb) {
            fbc = p_choose_fb(c->dpy, screen, k_fb_win_srgb, &nfbc);
            if (fbc != NULL && nfbc >= 1) {
                bool matched = false;
                chosen_fbc = gles3_glx_pick_fbconfig_(c->dpy, screen, fbc, nfbc,
                                                      p_def_vis, p_vis_id, p_get_vi, p_xfree, &matched);
                if (matched) {
                    c->base.has_srgb_swapchain = true;
                    c->base.has_window_surface = true;
                } else {
                    p_xfree(fbc);
                    fbc = NULL;
                    chosen_fbc = NULL;
                    nfbc = 0;
                }
            } else {
                if (fbc != NULL) p_xfree(fbc);
                fbc = NULL;
                nfbc = 0;
            }
        }
        if (fbc == NULL) {
            fbc = p_choose_fb(c->dpy, screen, k_fb_win, &nfbc);
            if (fbc != NULL && nfbc >= 1) {
                chosen_fbc = gles3_glx_pick_fbconfig_(c->dpy, screen, fbc, nfbc,
                                                      p_def_vis, p_vis_id, p_get_vi, p_xfree, NULL);
                c->base.has_window_surface = true;
            }
        }
        if (fbc == NULL || nfbc < 1) {
            if (fbc != NULL) p_xfree(fbc);
            fbc = p_choose_fb(c->dpy, screen, k_fb_pb, &nfbc);
            if (fbc != NULL && nfbc >= 1) chosen_fbc = fbc[0];
        }
        if (fbc == NULL || nfbc < 1) {
            if (fbc != NULL) p_xfree(fbc);
            gles3_glx_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: no Pbuffer FBConfig");
        }
        /* Probe whether any RGBA8888 WINDOW FBConfig exposes a 32-bit ARGB visual (RFC-0030 §4.2). */
        if (c->base.has_window_surface && p_get_vi != NULL) {
            static const int k_fb_argb32[] = {
                LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
                LNV_GLX_DRAWABLE_TYPE, LNV_GLX_WINDOW_BIT,
                LNV_GLX_DOUBLEBUFFER, 1,
                LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8, LNV_GLX_ALPHA_SIZE, 8,
                0
            };
            int na = 0, ai;
            LnvGLXFBConfig *af = p_choose_fb(c->dpy, screen, k_fb_argb32, &na);
            if (af != NULL) {
                for (ai = 0; ai < na; ++ai) {
                    LnvXVisualInfo_ *vi = p_get_vi(c->dpy, af[ai]);
                    if (vi != NULL) {
                        bool is32 = (vi->depth == 32);
                        p_xfree(vi);
                        if (is32) {
                            c->base.has_transparent_swapchain = true;
                            break;
                        }
                    }
                }
                p_xfree(af);
            }
        }
    }

    {
        void *s;
        s = c->glXGetProcAddress((const unsigned char *)"glXCreateContextAttribsARB");
        memcpy(&p_create_attribs, &s, sizeof(s));
        s = c->glXGetProcAddress((const unsigned char *)"glXSwapIntervalEXT");
        memcpy(&c->glXSwapIntervalEXT, &s, sizeof(s));
        s = c->glXGetProcAddress((const unsigned char *)"glXSwapIntervalMESA");
        memcpy(&c->glXSwapIntervalMESA, &s, sizeof(s));
        s = c->glXGetProcAddress((const unsigned char *)"glXSwapIntervalSGI");
        memcpy(&c->glXSwapIntervalSGI, &s, sizeof(s));
    }
    if (p_create_attribs == NULL) {
        c->fbc = chosen_fbc;
        p_xfree(fbc);
        gles3_glx_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: glXCreateContextAttribsARB unavailable");
    }

    {
        bool has_rob_ext = gles3_glx_has_ext_(glx_exts, "GLX_ARB_create_context_robustness");
        static const int k_pb[] = {LNV_GLX_PBUFFER_WIDTH, 1, LNV_GLX_PBUFFER_HEIGHT, 1, 0};
        static const int k_ctx_rob[] = {
            LNV_GLX_CONTEXT_MAJOR_VERSION_ARB, 3,
            LNV_GLX_CONTEXT_MINOR_VERSION_ARB, 3,
            LNV_GLX_CONTEXT_PROFILE_MASK_ARB, LNV_GLX_CONTEXT_CORE_PROFILE_BIT_ARB,
            LNV_GLX_CONTEXT_FLAGS_ARB, LNV_GLX_CONTEXT_ROBUST_ACCESS_BIT_ARB,
            LNV_GLX_CONTEXT_RESET_NOTIFICATION_STRATEGY_ARB, LNV_GLX_LOSE_CONTEXT_ON_RESET_ARB,
            0
        };
        static const int k_ctx[] = {
            LNV_GLX_CONTEXT_MAJOR_VERSION_ARB, 3,
            LNV_GLX_CONTEXT_MINOR_VERSION_ARB, 3,
            LNV_GLX_CONTEXT_PROFILE_MASK_ARB, LNV_GLX_CONTEXT_CORE_PROFILE_BIT_ARB,
            0
        };
        PfnXErrorHandler prev_handler;
        /* Guard against Xlib's default error handler calling exit() if GL 3.3 Core is unsupported. */
        prev_handler = gles3_glx_xerr_begin_(c->XSetErrorHandler, c->dpy);
        c->pbuf = p_create_pb(c->dpy, chosen_fbc, k_pb);
        if (c->pbuf != 0ul) {
            if (has_rob_ext) {
                c->glx_ctx = p_create_attribs(c->dpy, chosen_fbc, NULL, 1, k_ctx_rob);
                c->XSync(c->dpy, 0);
                if (c->glx_ctx != NULL && g_glx_xerr_seen_ == 0) {
                    c->base.has_robustness = true;
                } else {
                    if (c->glx_ctx != NULL) c->glXDestroyContext(c->dpy, c->glx_ctx);
                    c->glx_ctx = NULL;
                    g_glx_xerr_seen_ = 0;
                }
            }
            if (c->glx_ctx == NULL) {
                c->glx_ctx = p_create_attribs(c->dpy, chosen_fbc, NULL, 1, k_ctx);
            }
        }
        c->XSync(c->dpy, 0);
        if (!g_glx_xerr_seen_ && c->pbuf != 0ul && c->glx_ctx != NULL) {
            made_current = gles3_glx_make_current_(&c->base);
            c->XSync(c->dpy, 0);
        }
        gles3_glx_xerr_end_(c->XSetErrorHandler, prev_handler, &create_ei);
        xerr = create_ei.seen;
    }
    c->fbc = chosen_fbc;
    if (p_get_vi != NULL) {
        LnvXVisualInfo_ *cv = p_get_vi(c->dpy, chosen_fbc);
        if (cv != NULL) {
            c->fbc_vid = cv->visualid;
            p_xfree(cv);
        }
    }
    p_xfree(fbc);
    if (xerr != 0 || c->pbuf == 0ul || c->glx_ctx == NULL || !made_current) {
        int had_pbuf = (c->pbuf != 0ul);
        int had_ctx = (c->glx_ctx != NULL);
        int had_srgb = c->base.has_srgb_swapchain ? 1 : 0;
        int had_rob = c->base.has_robustness ? 1 : 0;
        gles3_glx_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 GLX: failed to create OpenGL 3.3 Core context (xerr=%d/%u:%u.%u pbuf=%d ctx=%d cur=%d srgb=%d rob=%d)",
                                xerr, (unsigned)create_ei.code, (unsigned)create_ei.req, (unsigned)create_ei.min,
                                had_pbuf, had_ctx, made_current ? 1 : 0, had_srgb, had_rob);
    }

    *out_ctx = &c->base;
    return LNV_OK;
}

#endif /* LNV_PLATFORM_LINUX */
