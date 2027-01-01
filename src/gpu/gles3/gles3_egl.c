/*
 * Lunivect GPU - EGL 1.4/1.5 offscreen context creation for Android and Linux (ADR-0020 §2.2).
 * SPDX-License-Identifier: MIT
 *
 * Dynamically loads libEGL and libGLESv2 via dlopen (zero link-time dependency).
 */
#include "gles3_gl_defs.h"
#include "../common/unseen.h"

#if defined(LNV_PLATFORM_ANDROID) || defined(LNV_PLATFORM_LINUX)

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *LnvEGLDisplay;
typedef void *LnvEGLConfig;
typedef void *LnvEGLSurface;
typedef void *LnvEGLContext;
typedef unsigned int LnvEGLBoolean;
typedef int32_t LnvEGLint;
typedef unsigned int LnvEGLenum;

#define LNV_EGL_FALSE 0u
#define LNV_EGL_TRUE  1u
#define LNV_EGL_NO_DISPLAY ((LnvEGLDisplay)0)
#define LNV_EGL_NO_SURFACE ((LnvEGLSurface)0)
#define LNV_EGL_NO_CONTEXT ((LnvEGLContext)0)
#define LNV_EGL_DEFAULT_DISPLAY ((void *)0)

#define LNV_EGL_SUCCESS               0x3000
#define LNV_EGL_BAD_ALLOC             0x3003
#define LNV_EGL_BAD_CONFIG            0x3005
#define LNV_EGL_BAD_MATCH             0x3009
#define LNV_EGL_BAD_NATIVE_WINDOW     0x300B
#define LNV_EGL_BAD_SURFACE           0x300D
#define LNV_EGL_CONTEXT_LOST          0x300E
#define LNV_EGL_NONE                  0x3038
#define LNV_EGL_RED_SIZE              0x3024
#define LNV_EGL_GREEN_SIZE            0x3023
#define LNV_EGL_BLUE_SIZE             0x3022
#define LNV_EGL_ALPHA_SIZE            0x3021
#define LNV_EGL_NATIVE_VISUAL_ID      0x302E
#define LNV_EGL_SURFACE_TYPE          0x3033
#define LNV_EGL_PBUFFER_BIT           0x0001
#define LNV_EGL_WINDOW_BIT            0x0004
#define LNV_EGL_RENDERABLE_TYPE       0x3040
#define LNV_EGL_OPENGL_ES2_BIT        0x0004
#define LNV_EGL_OPENGL_ES3_BIT        0x0040
#define LNV_EGL_WIDTH                 0x3057
#define LNV_EGL_HEIGHT                0x3056
#define LNV_EGL_DRAW                  0x3059
#define LNV_EGL_GL_COLORSPACE         0x309D
#define LNV_EGL_GL_COLORSPACE_SRGB    0x3089
#define LNV_EGL_GL_COLORSPACE_DISPLAY_P3_PASSTHROUGH 0x3490    /* EGL_EXT_gl_colorspace_display_p3_passthrough: whoever draws has applied the curve */
#define LNV_EGL_CONTEXT_CLIENT_VERSION 0x3098
#define LNV_EGL_CONTEXT_MAJOR_VERSION  0x3098
#define LNV_EGL_CONTEXT_MINOR_VERSION  0x30FB
#define LNV_EGL_OPENGL_ES_API         0x30A0
#define LNV_EGL_EXTENSIONS            0x3055
#define LNV_EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT 0x3138
#define LNV_EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY     0x31BD
#define LNV_EGL_LOSE_CONTEXT_ON_RESET                          0x31BF
#define LNV_EGL_PLATFORM_X11_KHR                               0x31D5
#define LNV_EGL_PLATFORM_WAYLAND_KHR                           0x31D8
#define LNV_EGL_PLATFORM_SURFACELESS_MESA                      0x31DD

typedef LnvEGLDisplay (*PfnEglGetDisplay)(void *native_display);
typedef LnvEGLDisplay (*PfnEglGetPlatformDisplay)(LnvEGLenum platform, void *native_display, const void *attribs);
typedef LnvEGLBoolean (*PfnEglInitialize)(LnvEGLDisplay dpy, LnvEGLint *major, LnvEGLint *minor);
typedef LnvEGLBoolean (*PfnEglTerminate)(LnvEGLDisplay dpy);
typedef const char *(*PfnEglQueryString)(LnvEGLDisplay dpy, LnvEGLint name);
typedef LnvEGLBoolean (*PfnEglBindAPI)(LnvEGLenum api);
typedef LnvEGLBoolean (*PfnEglChooseConfig)(LnvEGLDisplay dpy, const LnvEGLint *attrib_list, LnvEGLConfig *configs,
                                            LnvEGLint config_size, LnvEGLint *num_config);
typedef LnvEGLSurface (*PfnEglCreatePbufferSurface)(LnvEGLDisplay dpy, LnvEGLConfig config, const LnvEGLint *attrib_list);
typedef LnvEGLSurface (*PfnEglCreateWindowSurface)(LnvEGLDisplay dpy, LnvEGLConfig config, uintptr_t win,
                                                   const LnvEGLint *attrib_list);
typedef LnvEGLBoolean (*PfnEglDestroySurface)(LnvEGLDisplay dpy, LnvEGLSurface surface);
typedef LnvEGLBoolean (*PfnEglQuerySurface)(LnvEGLDisplay dpy, LnvEGLSurface surface, LnvEGLint attribute,
                                            LnvEGLint *value);
typedef LnvEGLBoolean (*PfnEglSwapBuffers)(LnvEGLDisplay dpy, LnvEGLSurface surface);
typedef LnvEGLBoolean (*PfnEglSwapInterval)(LnvEGLDisplay dpy, LnvEGLint interval);
/* EGL_ANDROID_get_frame_timestamps */
#define LNV_EGL_TIMESTAMPS            0x3430
#define LNV_EGL_COMPOSITE_INTERVAL    0x3432
#define LNV_EGL_DISPLAY_PRESENT_TIME  0x343A
#define LNV_EGL_TIMESTAMP_PENDING     ((int64_t)-2)
#define LNV_EGL_TIMESTAMP_INVALID     ((int64_t)-1)
typedef LnvEGLBoolean (*PfnEglSurfaceAttrib)(LnvEGLDisplay dpy, LnvEGLSurface surface, LnvEGLint attribute, LnvEGLint value);
typedef LnvEGLBoolean (*PfnEglGetNextFrameId)(LnvEGLDisplay dpy, LnvEGLSurface surface, uint64_t *id);
typedef LnvEGLBoolean (*PfnEglGetFrameTimestampSupported)(LnvEGLDisplay dpy, LnvEGLSurface surface, LnvEGLint name);
typedef LnvEGLBoolean (*PfnEglGetFrameTimestamps)(LnvEGLDisplay dpy, LnvEGLSurface surface, uint64_t id, LnvEGLint count, const LnvEGLint *names,
                                                  int64_t *values);
typedef LnvEGLBoolean (*PfnEglGetCompositorTiming)(LnvEGLDisplay dpy, LnvEGLSurface surface, LnvEGLint count, const LnvEGLint *names, int64_t *values);
typedef void *(*PfnWlEglWindowCreate)(void *surface, int width, int height);
typedef void (*PfnWlEglWindowDestroy)(void *egl_window);
typedef void (*PfnWlEglWindowResize)(void *egl_window, int width, int height, int dx, int dy);
typedef LnvEGLContext (*PfnEglCreateContext)(LnvEGLDisplay dpy, LnvEGLConfig config, LnvEGLContext share_context,
                                             const LnvEGLint *attrib_list);
typedef LnvEGLBoolean (*PfnEglDestroyContext)(LnvEGLDisplay dpy, LnvEGLContext ctx);
typedef LnvEGLBoolean (*PfnEglMakeCurrent)(LnvEGLDisplay dpy, LnvEGLSurface draw, LnvEGLSurface read, LnvEGLContext ctx);
typedef LnvEGLContext (*PfnEglGetCurrentContext)(void);
typedef LnvEGLSurface (*PfnEglGetCurrentSurface)(LnvEGLint readdraw);
typedef void *(*PfnEglGetProcAddress)(const char *procname);
typedef LnvEGLint (*PfnEglGetError)(void);

typedef struct LnvEglDisplayRef_ {
    LnvEGLDisplay dpy;
    int refs;
} LnvEglDisplayRef_;

static pthread_mutex_t g_egl_dpy_mu_ = PTHREAD_MUTEX_INITIALIZER;
static LnvEglDisplayRef_ g_egl_dpy_refs_[16];

static bool gles3_egl_dpy_acquire_(LnvEGLDisplay dpy, PfnEglInitialize p_init, LnvEGLint *out_maj, LnvEGLint *out_min)
{
    size_t i;
    LnvEGLint maj = 0, min = 0;
    if (dpy == LNV_EGL_NO_DISPLAY) return false;
    /* Call eglInitialize outside g_egl_dpy_mu_ to avoid lock-order inversion with EGL/XCB internals;
     * per EGL 1.4/1.5 spec, eglInitialize on an already-initialized display is idempotent. */
    if (p_init(dpy, &maj, &min) != LNV_EGL_TRUE) return false;
    if (out_maj != NULL) *out_maj = maj;
    if (out_min != NULL) *out_min = min;
    pthread_mutex_lock(&g_egl_dpy_mu_);
    for (i = 0u; i < sizeof(g_egl_dpy_refs_) / sizeof(g_egl_dpy_refs_[0]); ++i) {
        if (g_egl_dpy_refs_[i].dpy == dpy) {
            g_egl_dpy_refs_[i].refs++;
            pthread_mutex_unlock(&g_egl_dpy_mu_);
            return true;
        }
    }
    for (i = 0u; i < sizeof(g_egl_dpy_refs_) / sizeof(g_egl_dpy_refs_[0]); ++i) {
        if (g_egl_dpy_refs_[i].dpy == LNV_EGL_NO_DISPLAY) {
            g_egl_dpy_refs_[i].dpy = dpy;
            g_egl_dpy_refs_[i].refs = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_egl_dpy_mu_);
    return true;
}

static void gles3_egl_dpy_release_(LnvEGLDisplay dpy)
{
    size_t i;
    if (dpy == LNV_EGL_NO_DISPLAY) return;
    pthread_mutex_lock(&g_egl_dpy_mu_);
    for (i = 0u; i < sizeof(g_egl_dpy_refs_) / sizeof(g_egl_dpy_refs_[0]); ++i) {
        if (g_egl_dpy_refs_[i].dpy == dpy) {
            if (g_egl_dpy_refs_[i].refs > 0) g_egl_dpy_refs_[i].refs--;
            /* Intentionally NEVER call eglTerminate even when refs hits 0: EGL_DEFAULT_DISPLAY
             * and Mesa surfaceless displays are process-wide singletons; terminating them
             * invalidates other LnvGpuDevice instances or host EGL users in the same process. */
            break;
        }
    }
    pthread_mutex_unlock(&g_egl_dpy_mu_);
}

typedef struct LnvGlEglCtx_ {
    LnvGlPlatformCtx_ base;
    const LnvAllocator *alloc;
    void *lib_egl;
    void *lib_gles;
    void *lib_wl_egl;
    LnvEGLDisplay dpy;
    bool dpy_acquired;
    bool dpy_is_surfaceless;
    bool dpy_is_wayland;
    void *wl_display;
    LnvEGLConfig cfg;
    LnvEGLSurface surf;
    LnvEGLContext egl_ctx;
    PfnEglChooseConfig eglChooseConfig;
    PfnEglCreateWindowSurface eglCreateWindowSurface;
    PfnEglDestroySurface eglDestroySurface;
    PfnEglQuerySurface eglQuerySurface;
    PfnEglDestroyContext eglDestroyContext;
    PfnEglMakeCurrent eglMakeCurrent;
    PfnEglGetCurrentContext eglGetCurrentContext;
    PfnEglGetCurrentSurface eglGetCurrentSurface;
    PfnEglSwapBuffers eglSwapBuffers;
    PfnEglSwapInterval eglSwapInterval;
    PfnEglGetProcAddress eglGetProcAddress;
    PfnEglGetError eglGetError;
    PfnEglSurfaceAttrib eglSurfaceAttrib;
    PfnEglGetNextFrameId eglGetNextFrameId;                          /* these four all or none */
    PfnEglGetFrameTimestampSupported eglGetFrameTimestampSupported;
    PfnEglGetFrameTimestamps eglGetFrameTimestamps;
    PfnEglGetCompositorTiming eglGetCompositorTiming;
    PfnWlEglWindowCreate wl_egl_window_create;
    PfnWlEglWindowDestroy wl_egl_window_destroy;
    PfnWlEglWindowResize wl_egl_window_resize;
} LnvGlEglCtx_;

typedef struct LnvGlEglSc_ {
    LnvEGLSurface surf;          /* none: the window did not take one the last time */
    uintptr_t android_win;       /* 0: another system's */
    bool srgb, p3;
    void *wl_win;
    uint32_t width;
    uint32_t height;
    bool timed;                  /* the system says when they are seen, and `unseen` is used */
    LnvGpuUnseen_ unseen;
} LnvGlEglSc_;

static LnvResult gles3_egl_surface_err_(LnvGlEglCtx_ *c, LnvContext *ctx, const char *op)
{
    LnvEGLint err = (c != NULL && c->eglGetError != NULL) ? c->eglGetError() : LNV_EGL_SUCCESS;
    if (err == LNV_EGL_CONTEXT_LOST) {
        return lnv_context_fail(ctx, LNV_ERR_DEVICE_LOST, "GLES3 EGL: %s: EGL_CONTEXT_LOST", op);
    }
    if (err == LNV_EGL_BAD_SURFACE || err == LNV_EGL_BAD_NATIVE_WINDOW || err == LNV_EGL_BAD_ALLOC) {
        return lnv_context_fail(ctx, LNV_ERR_BUSY, "GLES3 EGL: %s: surface unavailable (0x%x)", op, (unsigned)err);
    }
    return lnv_context_fail(ctx, LNV_ERR_IO, "GLES3 EGL: %s failed (0x%x)", op, (unsigned)err);
}

static const LnvEGLint k_egl_srgb_attribs[] = {LNV_EGL_GL_COLORSPACE, LNV_EGL_GL_COLORSPACE_SRGB, LNV_EGL_NONE};

/* The first frame of sc->surf is the one after `presents`. */
static void gles3_egl_sc_time_(LnvGlEglCtx_ *c, LnvGlEglSc_ *sc, uint64_t presents)
{
    if (c->eglGetFrameTimestamps == NULL) return;
    sc->timed = c->eglGetFrameTimestampSupported(c->dpy, sc->surf, LNV_EGL_DISPLAY_PRESENT_TIME) == LNV_EGL_TRUE &&
                c->eglSurfaceAttrib(c->dpy, sc->surf, LNV_EGL_TIMESTAMPS, 1) == LNV_EGL_TRUE;
    if (!sc->timed && c->eglGetError != NULL) (void)c->eglGetError();
    lnv_gpu_unseen_reset_(&sc->unseen, presents);
}

/* The colour space belongs to the EGL surface, and an Android window can have only one of those: the one that is there goes first. */
static bool gles3_egl_sc_reopen_(LnvGlEglCtx_ *c, LnvGlEglSc_ *sc)
{
    static const LnvEGLint k_p3[] = {LNV_EGL_GL_COLORSPACE, LNV_EGL_GL_COLORSPACE_DISPLAY_P3_PASSTHROUGH, LNV_EGL_NONE};
    const bool report = sc->unseen.report;
    (void)c->eglMakeCurrent(c->dpy, c->surf, c->surf, c->egl_ctx);
    if (sc->surf != LNV_EGL_NO_SURFACE) c->eglDestroySurface(c->dpy, sc->surf);
    sc->surf = c->eglCreateWindowSurface(c->dpy, c->cfg, sc->android_win, sc->p3 ? k_p3 : sc->srgb ? k_egl_srgb_attribs : NULL);
    if (sc->surf != LNV_EGL_NO_SURFACE && c->eglMakeCurrent(c->dpy, sc->surf, sc->surf, c->egl_ctx) != LNV_EGL_TRUE) {
        (void)c->eglMakeCurrent(c->dpy, c->surf, c->surf, c->egl_ctx);
        c->eglDestroySurface(c->dpy, sc->surf);
        sc->surf = LNV_EGL_NO_SURFACE;
    }
    if (sc->surf == LNV_EGL_NO_SURFACE) return false;
    if (c->eglSwapInterval != NULL) (void)c->eglSwapInterval(c->dpy, 1);
    (void)c->eglMakeCurrent(c->dpy, c->surf, c->surf, c->egl_ctx);
    gles3_egl_sc_time_(c, sc, sc->unseen.presents);
    lnv_gpu_unseen_report_(&sc->unseen, report && sc->timed);
    return true;
}

static LnvResult gles3_egl_sc_set_p3_(LnvGlPlatformCtx_ *base, LnvContext *ctx, void *sc_ptr, bool p3, bool srgb)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    const bool p3_before = sc->p3, srgb_before = sc->srgb;
    LnvEGLint err;
    if (p3 == p3_before && srgb == srgb_before) return LNV_OK;
    if (sc->android_win == 0u || (srgb && !base->has_srgb_swapchain)) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: the surface of this window stays as it was made");
    }
    sc->p3 = p3;
    sc->srgb = srgb;
    if (gles3_egl_sc_reopen_(c, sc)) return LNV_OK;
    err = c->eglGetError != NULL ? c->eglGetError() : LNV_EGL_SUCCESS;
    sc->p3 = p3_before;
    sc->srgb = srgb_before;
    (void)gles3_egl_sc_reopen_(c, sc);          /* else the next frame tries again */
    return lnv_context_fail(ctx, LNV_ERR_IO, "GLES3 EGL: the window did not take a surface of the other colour space (0x%x)", (unsigned)err);
}

static LnvResult gles3_egl_sc_create_(LnvGlPlatformCtx_ *base, LnvContext *ctx, const LnvNativeSurface *surface,
                                      uint32_t width, uint32_t height, bool srgb, bool premul, void **out_sc)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    LnvGlEglSc_ *sc;
    LnvEGLConfig use_cfg = c->cfg;
    uintptr_t native_win = 0u;
    void *wl_win = NULL;
    LnvEGLSurface egl_surf;

    *out_sc = NULL;
    if (c->eglCreateWindowSurface == NULL || c->eglSwapBuffers == NULL || c->cfg == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: window surfaces unavailable");
    }
    if (srgb && !c->base.has_srgb_swapchain) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 EGL: sRGB swapchain requires EGL 1.5 or EGL_KHR_gl_colorspace");
    }
    if (premul && !c->base.has_transparent_swapchain) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 EGL: premultiplied transparent swapchain unsupported");
    }
    if (surface->kind == LNV_NATIVE_SURFACE_ANDROID) {
        if (surface->window == NULL) return LNV_ERR_INVALID_ARGUMENT;
        native_win = (uintptr_t)surface->window;
    } else if (surface->kind == LNV_NATIVE_SURFACE_XLIB || surface->kind == LNV_NATIVE_SURFACE_XCB) {
        if (surface->window_id == 0u) return LNV_ERR_INVALID_ARGUMENT;
        if (c->dpy_is_surfaceless) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 EGL: surfaceless EGLDisplay cannot create X11 window surface");
        }
        if (c->dpy_is_wayland) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 EGL: Wayland EGLDisplay cannot create X11 window surface");
        }
#if defined(LNV_PLATFORM_LINUX)
        if (premul) {
            typedef struct LnvEglXWinAttr_ {
                int x, y, width, height, border_width, depth;
                void *visual;
                unsigned char pad[256];
            } LnvEglXWinAttr_;
            typedef void *(*PfnXOpen)(const char *);
            typedef int (*PfnXClose)(void *);
            typedef int (*PfnXAttrs)(void *, unsigned long, LnvEglXWinAttr_ *);
            typedef unsigned long (*PfnXVisId)(void *);
            static bool x11_probed = false;
            static PfnXOpen p_open = NULL;
            static PfnXClose p_close = NULL;
            static PfnXAttrs p_attrs = NULL;
            static PfnXVisId p_vid = NULL;
            void *xdpy = surface->display;
            bool own_xdpy = false;
            LnvEglXWinAttr_ wa;
            unsigned long win_vid = 0ul;
            if (!x11_probed) {
                void *lx = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
                x11_probed = true;
                if (lx != NULL) {
                    void *s;
                    s = dlsym(lx, "XOpenDisplay"); memcpy(&p_open, &s, sizeof(s));
                    s = dlsym(lx, "XCloseDisplay"); memcpy(&p_close, &s, sizeof(s));
                    s = dlsym(lx, "XGetWindowAttributes"); memcpy(&p_attrs, &s, sizeof(s));
                    s = dlsym(lx, "XVisualIDFromVisual"); memcpy(&p_vid, &s, sizeof(s));
                }
            }
            if (xdpy == NULL && p_open != NULL) {
                xdpy = p_open(NULL);
                own_xdpy = (xdpy != NULL);
            }
            memset(&wa, 0, sizeof(wa));
            if (xdpy == NULL || p_attrs == NULL || p_vid == NULL ||
                p_attrs(xdpy, (unsigned long)surface->window_id, &wa) == 0 || wa.visual == NULL || wa.depth != 32) {
                if (own_xdpy && p_close != NULL) (void)p_close(xdpy);
                return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                        "GLES3 EGL: transparent X11 swapchain requires a 32-bit ARGB window");
            }
            win_vid = p_vid(wa.visual);
            if (own_xdpy && p_close != NULL) (void)p_close(xdpy);
            if (c->eglChooseConfig != NULL && win_vid != 0ul) {
                LnvEGLint match_attribs[] = {
                    LNV_EGL_SURFACE_TYPE, LNV_EGL_WINDOW_BIT,
                    LNV_EGL_RENDERABLE_TYPE, LNV_EGL_OPENGL_ES3_BIT,
                    LNV_EGL_RED_SIZE, 8, LNV_EGL_GREEN_SIZE, 8, LNV_EGL_BLUE_SIZE, 8, LNV_EGL_ALPHA_SIZE, 8,
                    LNV_EGL_NATIVE_VISUAL_ID, (LnvEGLint)win_vid,
                    LNV_EGL_NONE
                };
                LnvEGLConfig matched = NULL;
                LnvEGLint nm = 0;
                if (c->eglChooseConfig(c->dpy, match_attribs, &matched, 1, &nm) && nm >= 1 && matched != NULL) {
                    use_cfg = matched;
                } else {
                    return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                            "GLES3 EGL: no alpha-8 EGLConfig matches 32-bit X11 visual 0x%lx",
                                            win_vid);
                }
            }
        }
#endif
        native_win = (uintptr_t)surface->window_id;
    } else if (surface->kind == LNV_NATIVE_SURFACE_WAYLAND) {
        if (surface->window == NULL || surface->display == NULL) return LNV_ERR_INVALID_ARGUMENT;
        /* A wl_surface is bound to the wl_display that created it; mixing with EGL_DEFAULT_DISPLAY crashes.
         * Full compatible_surface device binding lands in Part 3c. */
        if (!c->dpy_is_wayland || c->wl_display != surface->display) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 EGL: Wayland surface wl_display does not match EGL device display");
        }
        if (c->lib_wl_egl == NULL) {
            c->lib_wl_egl = dlopen("libwayland-egl.so.1", RTLD_NOW | RTLD_LOCAL);
            if (c->lib_wl_egl != NULL) {
                void *s;
                s = dlsym(c->lib_wl_egl, "wl_egl_window_create"); memcpy(&c->wl_egl_window_create, &s, sizeof(s));
                s = dlsym(c->lib_wl_egl, "wl_egl_window_destroy"); memcpy(&c->wl_egl_window_destroy, &s, sizeof(s));
                s = dlsym(c->lib_wl_egl, "wl_egl_window_resize"); memcpy(&c->wl_egl_window_resize, &s, sizeof(s));
            }
        }
        if (c->wl_egl_window_create == NULL || c->wl_egl_window_destroy == NULL) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: libwayland-egl.so.1 unavailable");
        }
        wl_win = c->wl_egl_window_create(surface->window, (int)width, (int)height);
        if (wl_win == NULL) return LNV_ERR_OUT_OF_MEMORY;
        native_win = (uintptr_t)wl_win;
    } else {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: unsupported surface kind %u",
                                (unsigned)surface->kind);
    }

    egl_surf = c->eglCreateWindowSurface(c->dpy, use_cfg, native_win, srgb ? k_egl_srgb_attribs : NULL);
    if (egl_surf == LNV_EGL_NO_SURFACE) {
        LnvEGLint err = c->eglGetError != NULL ? c->eglGetError() : LNV_EGL_SUCCESS;
        if (wl_win != NULL) c->wl_egl_window_destroy(wl_win);
        if (srgb || err == LNV_EGL_BAD_MATCH || err == LNV_EGL_BAD_CONFIG || err == LNV_EGL_BAD_NATIVE_WINDOW) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 EGL: eglCreateWindowSurface incompatible with window/format (0x%x)",
                                    (unsigned)err);
        }
        return lnv_context_fail(ctx, LNV_ERR_IO, "GLES3 EGL: eglCreateWindowSurface failed (0x%x)", (unsigned)err);
    }

    /* Validate window surface usability immediately and configure FIFO VSync (swap interval = 1). */
    if (c->eglMakeCurrent(c->dpy, egl_surf, egl_surf, c->egl_ctx) != LNV_EGL_TRUE) {
        LnvEGLint err = c->eglGetError != NULL ? c->eglGetError() : LNV_EGL_SUCCESS;
        c->eglDestroySurface(c->dpy, egl_surf);
        if (wl_win != NULL) c->wl_egl_window_destroy(wl_win);
        (void)c->eglMakeCurrent(c->dpy, c->surf, c->surf, c->egl_ctx);
        if (err == LNV_EGL_CONTEXT_LOST) {
            return lnv_context_fail(ctx, LNV_ERR_DEVICE_LOST, "GLES3 EGL: swapchain test-bind: EGL_CONTEXT_LOST");
        }
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 EGL: window surface cannot be made current with ES3 context (0x%x)",
                                (unsigned)err);
    }
    if (c->eglSwapInterval != NULL) {
        (void)c->eglSwapInterval(c->dpy, 1);
    }
    (void)c->eglMakeCurrent(c->dpy, c->surf, c->surf, c->egl_ctx);

    sc = (LnvGlEglSc_ *)lnv_alloc(c->alloc, sizeof(*sc), LNV_ALIGNOF(LnvGlEglSc_));
    if (sc == NULL) {
        c->eglDestroySurface(c->dpy, egl_surf);
        if (wl_win != NULL) c->wl_egl_window_destroy(wl_win);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(sc, 0, sizeof(*sc));
    sc->surf = egl_surf;
    sc->wl_win = wl_win;
    sc->width = width;
    sc->height = height;
    sc->android_win = surface->kind == LNV_NATIVE_SURFACE_ANDROID ? native_win : 0u;
    sc->srgb = srgb;
    gles3_egl_sc_time_(c, sc, 0u);
    *out_sc = sc;
    return LNV_OK;
}

static void gles3_egl_sc_destroy_(LnvGlPlatformCtx_ *base, void *sc_ptr)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    if (sc == NULL) return;
    if (c->eglMakeCurrent != NULL && c->dpy != LNV_EGL_NO_DISPLAY && c->egl_ctx != LNV_EGL_NO_CONTEXT) {
        c->eglMakeCurrent(c->dpy, c->surf, c->surf, c->egl_ctx);
    }
    if (sc->surf != LNV_EGL_NO_SURFACE && c->eglDestroySurface != NULL) {
        c->eglDestroySurface(c->dpy, sc->surf);
    }
    if (sc->wl_win != NULL && c->wl_egl_window_destroy != NULL) {
        c->wl_egl_window_destroy(sc->wl_win);
    }
    lnv_free(c->alloc, sc, sizeof(*sc), LNV_ALIGNOF(LnvGlEglSc_));
}

static LnvResult gles3_egl_sc_resize_(LnvGlPlatformCtx_ *base, void *sc_ptr, uint32_t width, uint32_t height)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    if (sc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    sc->width = width;
    sc->height = height;
    if (sc->wl_win != NULL && c->wl_egl_window_resize != NULL && width > 0u && height > 0u) {
        c->wl_egl_window_resize(sc->wl_win, (int)width, (int)height, 0, 0);
    }
    return LNV_OK;
}

static bool gles3_egl_sc_query_size_(LnvGlPlatformCtx_ *base, void *sc_ptr, uint32_t *out_w, uint32_t *out_h)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    LnvEGLint w = 0, h = 0;
    if (c == NULL || sc == NULL) return false;
    if (c->eglQuerySurface != NULL &&
        c->eglQuerySurface(c->dpy, sc->surf, LNV_EGL_WIDTH, &w) == LNV_EGL_TRUE &&
        c->eglQuerySurface(c->dpy, sc->surf, LNV_EGL_HEIGHT, &h) == LNV_EGL_TRUE &&
        w > 0 && h > 0) {
        *out_w = (uint32_t)w;
        *out_h = (uint32_t)h;
        return true;
    }
    *out_w = sc->width;
    *out_h = sc->height;
    return true;
}

static LnvResult gles3_egl_sc_make_current_(LnvGlPlatformCtx_ *base, LnvContext *ctx, void *sc_ptr)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    if (c == NULL || sc == NULL || c->eglMakeCurrent == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (sc->surf == LNV_EGL_NO_SURFACE && !gles3_egl_sc_reopen_(c, sc)) return gles3_egl_surface_err_(c, ctx, "eglCreateWindowSurface(again)");
    if (c->eglMakeCurrent(c->dpy, sc->surf, sc->surf, c->egl_ctx) != LNV_EGL_TRUE) {
        return gles3_egl_surface_err_(c, ctx, "eglMakeCurrent(window)");
    }
    return LNV_OK;
}

static LnvResult gles3_egl_sc_present_(LnvGlPlatformCtx_ *base, LnvContext *ctx, void *sc_ptr)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    uint64_t id = 0u;
    bool named;
    if (c == NULL || sc == NULL || c->eglSwapBuffers == NULL) return LNV_ERR_INVALID_ARGUMENT;
    named = sc->timed && c->eglGetNextFrameId(c->dpy, sc->surf, &id) == LNV_EGL_TRUE;
    if (c->eglSwapBuffers(c->dpy, sc->surf) != LNV_EGL_TRUE) {
        return gles3_egl_surface_err_(c, ctx, "eglSwapBuffers");
    }
    if (sc->timed) lnv_gpu_unseen_given_(&sc->unseen, named, id, lnv_time_now_ns());
    return LNV_OK;
}

static LnvResult gles3_egl_sc_set_present_feedback_(LnvGlPlatformCtx_ *base, void *sc_ptr, bool enabled, uint64_t present_count)
{
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    LNV_UNUSED(base);
    if (!sc->timed) return enabled ? LNV_ERR_UNSUPPORTED : LNV_OK;
    if (present_count != sc->unseen.presents) lnv_gpu_unseen_reset_(&sc->unseen, present_count);   /* the first one of a new device */
    lnv_gpu_unseen_report_(&sc->unseen, enabled);
    return LNV_OK;
}

static void gles3_egl_sc_ask_(LnvGlEglCtx_ *c, LnvGlEglSc_ *sc)
{
    static const LnvEGLint name = LNV_EGL_DISPLAY_PRESENT_TIME, interval = LNV_EGL_COMPOSITE_INTERVAL;
    uint32_t i = 0u;
    if (sc->unseen.count != 0u && lnv_gpu_unseen_wants_refresh_(&sc->unseen)) {
        int64_t ns = 0;
        if (c->eglGetCompositorTiming(c->dpy, sc->surf, 1, &interval, &ns) != LNV_EGL_TRUE) {
            if (c->eglGetError != NULL) (void)c->eglGetError();
            ns = 0;
        }
        lnv_gpu_unseen_refresh_(&sc->unseen, ns);
    }
    while (i < sc->unseen.count) {
        const uint64_t id = sc->unseen.at[i].id;
        int64_t at_ns = LNV_EGL_TIMESTAMP_PENDING;
        if (c->eglGetFrameTimestamps(c->dpy, sc->surf, id, 1, &name, &at_ns) != LNV_EGL_TRUE) {
            if (c->eglGetError != NULL) (void)c->eglGetError();
            lnv_gpu_unseen_told_(&sc->unseen, id, -1, 0u);  /* the system does not remember it any more */
        } else if (at_ns == LNV_EGL_TIMESTAMP_PENDING) {
            ++i;                                            /* a later one may have been seen: then this one was not */
            continue;
        } else {
            lnv_gpu_unseen_told_(&sc->unseen, id, at_ns, at_ns == LNV_EGL_TIMESTAMP_INVALID ? LNV_GPU_PRESENT_FEEDBACK_DROPPED : 0u);
        }
        i = 0u;
    }
}

static uint32_t gles3_egl_sc_poll_present_feedback_(LnvGlPlatformCtx_ *base, void *sc_ptr, LnvGpuPresentFeedback *out, uint32_t capacity)
{
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    if (!sc->timed) return 0u;
    gles3_egl_sc_ask_((LnvGlEglCtx_ *)base, sc);
    return lnv_gpu_unseen_take_(&sc->unseen, out, capacity);
}

/* Until few enough frames are on their way to the display (unseen.h). */
static LnvResult gles3_egl_sc_wait_(LnvGlPlatformCtx_ *base, void *sc_ptr, int64_t timeout_ns)
{
    LnvGlEglSc_ *sc = (LnvGlEglSc_ *)sc_ptr;
    if (!sc->timed) return LNV_OK;
    gles3_egl_sc_ask_((LnvGlEglCtx_ *)base, sc);
    return lnv_gpu_unseen_sleep_(&sc->unseen, timeout_ns);
}

static void *gles3_egl_dlsym_(void *lib, const char *name)
{
    return lib != NULL ? dlsym(lib, name) : NULL;
}

static void *gles3_egl_get_proc_(const char *name, void *user)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)user;
    void *p = NULL;
    /* Check libGLESv2 first for core GLES3 symbols (Android & EGL 1.4 drivers), then eglGetProcAddress. */
    if (c->lib_gles != NULL) p = dlsym(c->lib_gles, name);
    if (p == NULL && c->eglGetProcAddress != NULL) p = c->eglGetProcAddress(name);
    return p;
}

static bool gles3_egl_is_current_(LnvGlPlatformCtx_ *base)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    if (c == NULL || c->egl_ctx == LNV_EGL_NO_CONTEXT || c->eglGetCurrentContext == NULL) return false;
    if (c->eglGetCurrentContext() != c->egl_ctx) return false;
    if (c->eglGetCurrentSurface != NULL && c->eglGetCurrentSurface(LNV_EGL_DRAW) != c->surf) return false;
    return true;
}

static bool gles3_egl_make_current_(LnvGlPlatformCtx_ *base)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    if (c == NULL || c->eglMakeCurrent == NULL) return false;
    return c->eglMakeCurrent(c->dpy, c->surf, c->surf, c->egl_ctx) == LNV_EGL_TRUE;
}

static void gles3_egl_destroy_(LnvGlPlatformCtx_ *base)
{
    LnvGlEglCtx_ *c = (LnvGlEglCtx_ *)base;
    const LnvAllocator *alloc;
    if (c == NULL) return;
    alloc = c->alloc;
    if (c->dpy != LNV_EGL_NO_DISPLAY) {
        /* Only unbind if this context is currently bound on this thread (never clobber another EGL user). */
        if (c->egl_ctx != LNV_EGL_NO_CONTEXT && c->eglGetCurrentContext != NULL &&
            c->eglGetCurrentContext() == c->egl_ctx && c->eglMakeCurrent != NULL) {
            c->eglMakeCurrent(c->dpy, LNV_EGL_NO_SURFACE, LNV_EGL_NO_SURFACE, LNV_EGL_NO_CONTEXT);
        }
        if (c->egl_ctx != LNV_EGL_NO_CONTEXT && c->eglDestroyContext != NULL) {
            c->eglDestroyContext(c->dpy, c->egl_ctx);
        }
        if (c->surf != LNV_EGL_NO_SURFACE && c->eglDestroySurface != NULL) {
            c->eglDestroySurface(c->dpy, c->surf);
        }
        if (c->dpy_acquired) {
            gles3_egl_dpy_release_(c->dpy);
        }
    }
    if (c->lib_wl_egl != NULL) dlclose(c->lib_wl_egl);
    if (c->lib_gles != NULL) dlclose(c->lib_gles);
    if (c->lib_egl != NULL) dlclose(c->lib_egl);
    lnv_free(alloc, c, sizeof(*c), LNV_ALIGNOF(LnvGlEglCtx_));
}

static bool gles3_egl_has_ext_(const char *exts, const char *needle)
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

LnvResult lnv_gles3_ctx_create_egl_(LnvContext *ctx, uint32_t device_flags,
                                    const LnvNativeSurface *compat_surface, LnvGlPlatformCtx_ **out_ctx)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvGlEglCtx_ *c;
    PfnEglGetDisplay p_get_dpy = NULL;
    PfnEglGetPlatformDisplay p_get_plat_dpy = NULL;
    PfnEglInitialize p_init = NULL;
    PfnEglQueryString p_query_str = NULL;
    PfnEglBindAPI p_bind_api = NULL;
    PfnEglChooseConfig p_choose_cfg = NULL;
    PfnEglCreatePbufferSurface p_create_pb = NULL;
    PfnEglCreateContext p_create_ctx = NULL;
    LnvEGLConfig cfg = NULL;
    LnvEGLint num_cfg = 0;
    LnvEGLint egl_maj = 0, egl_min = 0;
    const char *dpy_exts = NULL;
    const char *client_exts = NULL;
    bool surfaceless = false;
    bool initialized = false;
    bool used_surfaceless_platform = false;
    bool want_wayland = (compat_surface != NULL && compat_surface->kind == LNV_NATIVE_SURFACE_WAYLAND &&
                         compat_surface->display != NULL);
    bool want_xlib = (compat_surface != NULL && compat_surface->kind == LNV_NATIVE_SURFACE_XLIB &&
                      compat_surface->display != NULL);
    (void)device_flags;

    *out_ctx = NULL;
    c = (LnvGlEglCtx_ *)lnv_alloc(alloc, sizeof(*c), LNV_ALIGNOF(LnvGlEglCtx_));
    if (c == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(c, 0, sizeof(*c));
    c->alloc = alloc;
    c->base.is_es = true;
    c->base.get_proc = gles3_egl_get_proc_;
    c->base.get_proc_user = c;
    c->base.destroy = gles3_egl_destroy_;
    c->base.is_current = gles3_egl_is_current_;
    c->base.make_current = gles3_egl_make_current_;
    c->base.swapchain_create = gles3_egl_sc_create_;
    c->base.swapchain_destroy = gles3_egl_sc_destroy_;
    c->base.swapchain_resize = gles3_egl_sc_resize_;
    c->base.swapchain_query_size = gles3_egl_sc_query_size_;
    c->base.swapchain_make_current = gles3_egl_sc_make_current_;
    c->base.swapchain_present = gles3_egl_sc_present_;
    c->base.swapchain_set_p3 = gles3_egl_sc_set_p3_;
    c->base.swapchain_set_present_feedback = gles3_egl_sc_set_present_feedback_;
    c->base.swapchain_poll_present_feedback = gles3_egl_sc_poll_present_feedback_;
    c->base.swapchain_wait = gles3_egl_sc_wait_;

#if defined(LNV_PLATFORM_ANDROID)
    c->lib_egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    c->lib_gles = dlopen("libGLESv3.so", RTLD_NOW | RTLD_LOCAL);
    if (c->lib_gles == NULL) c->lib_gles = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
#else
    /* Keep GLVND/Mesa mapped on Linux (RTLD_NODELETE): unloading Mesa mid-process drops global
     * EGL display caches and breaks driver TLS/atexit hooks. */
    {
        int dl_flags = RTLD_NOW | RTLD_LOCAL
#  if defined(RTLD_NODELETE)
                       | RTLD_NODELETE
#  endif
            ;
        c->lib_egl = dlopen("libEGL.so.1", dl_flags);
        if (c->lib_egl == NULL) c->lib_egl = dlopen("libEGL.so", dl_flags);
        c->lib_gles = dlopen("libGLESv2.so.2", dl_flags);
        if (c->lib_gles == NULL) c->lib_gles = dlopen("libGLESv2.so", dl_flags);
    }
#endif
    if (c->lib_egl == NULL) {
        gles3_egl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: could not load libEGL");
    }

    {
        void *s;
        s = gles3_egl_dlsym_(c->lib_egl, "eglGetDisplay"); memcpy(&p_get_dpy, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglInitialize"); memcpy(&p_init, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglQueryString"); memcpy(&p_query_str, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglBindAPI"); memcpy(&p_bind_api, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglChooseConfig"); memcpy(&p_choose_cfg, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglCreatePbufferSurface"); memcpy(&p_create_pb, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglCreateWindowSurface"); memcpy(&c->eglCreateWindowSurface, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglDestroySurface"); memcpy(&c->eglDestroySurface, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglQuerySurface"); memcpy(&c->eglQuerySurface, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglCreateContext"); memcpy(&p_create_ctx, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglDestroyContext"); memcpy(&c->eglDestroyContext, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglMakeCurrent"); memcpy(&c->eglMakeCurrent, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglGetCurrentContext"); memcpy(&c->eglGetCurrentContext, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglGetCurrentSurface"); memcpy(&c->eglGetCurrentSurface, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglSwapBuffers"); memcpy(&c->eglSwapBuffers, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglSwapInterval"); memcpy(&c->eglSwapInterval, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglGetProcAddress"); memcpy(&c->eglGetProcAddress, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglGetError"); memcpy(&c->eglGetError, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglSurfaceAttrib"); memcpy(&c->eglSurfaceAttrib, &s, sizeof(s));
    }
    if (!p_get_dpy || !p_init || !p_choose_cfg || !p_create_ctx || !c->eglDestroyContext ||
        !c->eglMakeCurrent || !c->eglGetCurrentContext || !c->eglGetProcAddress) {
        gles3_egl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: missing core EGL symbols");
    }

    if (p_query_str != NULL) {
        client_exts = p_query_str(LNV_EGL_NO_DISPLAY, LNV_EGL_EXTENSIONS);
    }

    /* Resolve eglGetPlatformDisplay(EXT) when EGL 1.5 or platform extensions are present. */
    {
        void *s = gles3_egl_dlsym_(c->lib_egl, "eglGetPlatformDisplay");
        if (s == NULL && (gles3_egl_has_ext_(client_exts, "EGL_EXT_platform_base") ||
                          gles3_egl_has_ext_(client_exts, "EGL_MESA_platform_surfaceless") ||
                          gles3_egl_has_ext_(client_exts, "EGL_KHR_platform_wayland") ||
                          gles3_egl_has_ext_(client_exts, "EGL_EXT_platform_wayland"))) {
            s = c->eglGetProcAddress("eglGetPlatformDisplayEXT");
        }
        if (s != NULL) memcpy(&p_get_plat_dpy, &s, sizeof(s));
    }

    if (want_wayland) {
        if (p_get_plat_dpy != NULL &&
            (gles3_egl_dlsym_(c->lib_egl, "eglGetPlatformDisplay") != NULL ||
             gles3_egl_has_ext_(client_exts, "EGL_KHR_platform_wayland") ||
             gles3_egl_has_ext_(client_exts, "EGL_EXT_platform_wayland"))) {
            c->dpy = p_get_plat_dpy(LNV_EGL_PLATFORM_WAYLAND_KHR, compat_surface->display, NULL);
        }
        if (c->dpy == LNV_EGL_NO_DISPLAY) {
            c->dpy = p_get_dpy(compat_surface->display);
        }
        if (!gles3_egl_dpy_acquire_(c->dpy, p_init, &egl_maj, &egl_min)) {
            LnvEGLint err = c->eglGetError ? c->eglGetError() : 0;
            c->dpy = LNV_EGL_NO_DISPLAY;
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 EGL: failed to initialize Wayland EGLDisplay (0x%x)", (unsigned)err);
        }
        c->dpy_acquired = true;
        c->dpy_is_wayland = true;
        c->wl_display = compat_surface->display;
        initialized = true;
    } else if (want_xlib) {
        if (p_get_plat_dpy != NULL &&
            (gles3_egl_dlsym_(c->lib_egl, "eglGetPlatformDisplay") != NULL ||
             gles3_egl_has_ext_(client_exts, "EGL_KHR_platform_x11") ||
             gles3_egl_has_ext_(client_exts, "EGL_EXT_platform_x11"))) {
            c->dpy = p_get_plat_dpy(LNV_EGL_PLATFORM_X11_KHR, compat_surface->display, NULL);
        }
        if (c->dpy == LNV_EGL_NO_DISPLAY) {
            c->dpy = p_get_dpy(compat_surface->display);
        }
        if (!gles3_egl_dpy_acquire_(c->dpy, p_init, &egl_maj, &egl_min)) {
            LnvEGLint err = c->eglGetError ? c->eglGetError() : 0;
            c->dpy = LNV_EGL_NO_DISPLAY;
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 EGL: failed to initialize X11 EGLDisplay (0x%x)", (unsigned)err);
        }
        c->dpy_acquired = true;
        initialized = true;
    }

#if defined(LNV_PLATFORM_LINUX)
    /* Under SOFTWARE mode with no explicit surface, prefer Mesa surfaceless here so gles3.c can
     * upgrade to windowed GLX when DISPLAY is set (even if WAYLAND_DISPLAY is also set; KI-1000). */
    if (!initialized && (device_flags & LNV_GPU_DEVICE_SOFTWARE) != 0u &&
        gles3_egl_has_ext_(client_exts, "EGL_MESA_platform_surfaceless") && p_get_plat_dpy != NULL) {
        c->dpy = p_get_plat_dpy(LNV_EGL_PLATFORM_SURFACELESS_MESA, LNV_EGL_DEFAULT_DISPLAY, NULL);
        if (gles3_egl_dpy_acquire_(c->dpy, p_init, &egl_maj, &egl_min)) {
            c->dpy_acquired = true;
            initialized = true;
            used_surfaceless_platform = true;
        } else {
            c->dpy = LNV_EGL_NO_DISPLAY;
        }
    }
#endif
    if (!initialized) {
        c->dpy = p_get_dpy(LNV_EGL_DEFAULT_DISPLAY);
        if (gles3_egl_dpy_acquire_(c->dpy, p_init, &egl_maj, &egl_min)) {
            c->dpy_acquired = true;
            initialized = true;
        } else {
            c->dpy = LNV_EGL_NO_DISPLAY;
        }
    }
    if (!initialized && gles3_egl_has_ext_(client_exts, "EGL_MESA_platform_surfaceless") && p_get_plat_dpy != NULL) {
        c->dpy = p_get_plat_dpy(LNV_EGL_PLATFORM_SURFACELESS_MESA, LNV_EGL_DEFAULT_DISPLAY, NULL);
        if (gles3_egl_dpy_acquire_(c->dpy, p_init, &egl_maj, &egl_min)) {
            c->dpy_acquired = true;
            initialized = true;
            used_surfaceless_platform = true;
        } else {
            c->dpy = LNV_EGL_NO_DISPLAY;
        }
    }
    if (!initialized) {
        gles3_egl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: eglInitialize failed");
    }
    c->dpy_is_surfaceless = used_surfaceless_platform;

    if (p_bind_api != NULL) (void)p_bind_api(LNV_EGL_OPENGL_ES_API);
    if (p_query_str != NULL) dpy_exts = p_query_str(c->dpy, LNV_EGL_EXTENSIONS);
    if (c->eglSurfaceAttrib != NULL && gles3_egl_has_ext_(dpy_exts, "EGL_ANDROID_get_frame_timestamps")) {
        void *next = c->eglGetProcAddress("eglGetNextFrameIdANDROID"), *has = c->eglGetProcAddress("eglGetFrameTimestampSupportedANDROID");
        void *get = c->eglGetProcAddress("eglGetFrameTimestampsANDROID"), *timing = c->eglGetProcAddress("eglGetCompositorTimingANDROID");
        if (next != NULL && has != NULL && get != NULL && timing != NULL) {
            memcpy(&c->eglGetNextFrameId, &next, sizeof(next));
            memcpy(&c->eglGetFrameTimestampSupported, &has, sizeof(has));
            memcpy(&c->eglGetFrameTimestamps, &get, sizeof(get));
            memcpy(&c->eglGetCompositorTiming, &timing, sizeof(timing));
            c->base.has_display_times = true;
        }
    }
    surfaceless = gles3_egl_has_ext_(dpy_exts, "EGL_KHR_surfaceless_context");
    c->base.has_srgb_swapchain = (egl_maj > 1 || (egl_maj == 1 && egl_min >= 5)) ||
                                 gles3_egl_has_ext_(dpy_exts, "EGL_KHR_gl_colorspace");
#if defined(LNV_PLATFORM_ANDROID)
    c->base.has_p3_swapchain = c->base.has_srgb_swapchain && gles3_egl_has_ext_(dpy_exts, "EGL_EXT_gl_colorspace_display_p3_passthrough");
#endif

    /* Choose an ES3-capable config (prefer WINDOW|PBUFFER so swapchains share the same config).
     * Wayland EGL drivers frequently expose WINDOW_BIT without PBUFFER_BIT when surfaceless is supported. */
    {
        static const LnvEGLint k_es3_win_pb[] = {
            LNV_EGL_SURFACE_TYPE, LNV_EGL_PBUFFER_BIT | LNV_EGL_WINDOW_BIT,
            LNV_EGL_RENDERABLE_TYPE, LNV_EGL_OPENGL_ES3_BIT,
            LNV_EGL_RED_SIZE, 8, LNV_EGL_GREEN_SIZE, 8, LNV_EGL_BLUE_SIZE, 8, LNV_EGL_ALPHA_SIZE, 8,
            LNV_EGL_NONE
        };
        static const LnvEGLint k_es3_win[] = {
            LNV_EGL_SURFACE_TYPE, LNV_EGL_WINDOW_BIT,
            LNV_EGL_RENDERABLE_TYPE, LNV_EGL_OPENGL_ES3_BIT,
            LNV_EGL_RED_SIZE, 8, LNV_EGL_GREEN_SIZE, 8, LNV_EGL_BLUE_SIZE, 8, LNV_EGL_ALPHA_SIZE, 8,
            LNV_EGL_NONE
        };
        static const LnvEGLint k_es3_pb[] = {
            LNV_EGL_SURFACE_TYPE, LNV_EGL_PBUFFER_BIT,
            LNV_EGL_RENDERABLE_TYPE, LNV_EGL_OPENGL_ES3_BIT,
            LNV_EGL_RED_SIZE, 8, LNV_EGL_GREEN_SIZE, 8, LNV_EGL_BLUE_SIZE, 8, LNV_EGL_ALPHA_SIZE, 8,
            LNV_EGL_NONE
        };
        static const LnvEGLint k_es3_any[] = {
            LNV_EGL_RENDERABLE_TYPE, LNV_EGL_OPENGL_ES3_BIT,
            LNV_EGL_RED_SIZE, 8, LNV_EGL_GREEN_SIZE, 8, LNV_EGL_BLUE_SIZE, 8, LNV_EGL_ALPHA_SIZE, 8,
            LNV_EGL_NONE
        };
        static const LnvEGLint k_es2_pb[] = {
            LNV_EGL_SURFACE_TYPE, LNV_EGL_PBUFFER_BIT,
            LNV_EGL_RENDERABLE_TYPE, LNV_EGL_OPENGL_ES2_BIT,
            LNV_EGL_RED_SIZE, 8, LNV_EGL_GREEN_SIZE, 8, LNV_EGL_BLUE_SIZE, 8, LNV_EGL_ALPHA_SIZE, 8,
            LNV_EGL_NONE
        };
        if (p_choose_cfg(c->dpy, k_es3_win_pb, &cfg, 1, &num_cfg) && num_cfg >= 1) {
            if (!used_surfaceless_platform) {
                c->base.has_window_surface = true;
#if defined(LNV_PLATFORM_LINUX)
                c->base.has_transparent_swapchain = true;
#endif
            }
        } else if (want_wayland && surfaceless &&
                   p_choose_cfg(c->dpy, k_es3_win, &cfg, 1, &num_cfg) && num_cfg >= 1) {
            c->base.has_window_surface = true;
#if defined(LNV_PLATFORM_LINUX)
            c->base.has_transparent_swapchain = true;
#endif
        } else {
            num_cfg = 0;
            (void)p_choose_cfg(c->dpy, k_es3_pb, &cfg, 1, &num_cfg);
        }
        if (num_cfg < 1) {
            num_cfg = 0;
            if (surfaceless) (void)p_choose_cfg(c->dpy, k_es3_any, &cfg, 1, &num_cfg);
        }
        if (num_cfg < 1) {
            (void)p_choose_cfg(c->dpy, k_es2_pb, &cfg, 1, &num_cfg);
        }
        if (num_cfg < 1) {
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: no suitable ES3 EGLConfig found");
        }
        c->cfg = cfg;
        c->eglChooseConfig = p_choose_cfg;
    }

    if (!surfaceless) {
        static const LnvEGLint k_pb_attribs[] = {LNV_EGL_WIDTH, 1, LNV_EGL_HEIGHT, 1, LNV_EGL_NONE};
        if (p_create_pb == NULL) {
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: missing eglCreatePbufferSurface");
        }
        c->surf = p_create_pb(c->dpy, cfg, k_pb_attribs);
        if (c->surf == LNV_EGL_NO_SURFACE) {
            unsigned err = c->eglGetError ? (unsigned)c->eglGetError() : 0u;
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: eglCreatePbufferSurface failed (0x%x)", err);
        }
    }

    {
        bool has_rob_ext = gles3_egl_has_ext_(dpy_exts, "EGL_EXT_create_context_robustness");
        static const LnvEGLint k_ctx_attribs_rob_ext[] = {
            LNV_EGL_CONTEXT_CLIENT_VERSION, 3,
            LNV_EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT, LNV_EGL_LOSE_CONTEXT_ON_RESET,
            LNV_EGL_NONE
        };
        static const LnvEGLint k_ctx_attribs_rob_15[] = {
            LNV_EGL_CONTEXT_MAJOR_VERSION, 3,
            LNV_EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY, LNV_EGL_LOSE_CONTEXT_ON_RESET,
            LNV_EGL_NONE
        };
        static const LnvEGLint k_ctx_attribs[] = {LNV_EGL_CONTEXT_CLIENT_VERSION, 3, LNV_EGL_NONE};
        if (has_rob_ext) {
            c->egl_ctx = p_create_ctx(c->dpy, cfg, LNV_EGL_NO_CONTEXT, k_ctx_attribs_rob_ext);
            if (c->egl_ctx != LNV_EGL_NO_CONTEXT) c->base.has_robustness = true;
        }
        if (c->egl_ctx == LNV_EGL_NO_CONTEXT && (egl_maj > 1 || (egl_maj == 1 && egl_min >= 5))) {
            c->egl_ctx = p_create_ctx(c->dpy, cfg, LNV_EGL_NO_CONTEXT, k_ctx_attribs_rob_15);
            if (c->egl_ctx != LNV_EGL_NO_CONTEXT) c->base.has_robustness = true;
        }
        if (c->egl_ctx == LNV_EGL_NO_CONTEXT) {
            c->egl_ctx = p_create_ctx(c->dpy, cfg, LNV_EGL_NO_CONTEXT, k_ctx_attribs);
        }
        if (c->egl_ctx == LNV_EGL_NO_CONTEXT) {
            unsigned err = c->eglGetError ? (unsigned)c->eglGetError() : 0u;
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: eglCreateContext(ES 3) failed (0x%x)", err);
        }
    }

    if (!gles3_egl_make_current_(&c->base)) {
        unsigned err = c->eglGetError ? (unsigned)c->eglGetError() : 0u;
        gles3_egl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: eglMakeCurrent failed (0x%x)", err);
    }

    *out_ctx = &c->base;
    return LNV_OK;
}

#endif /* LNV_PLATFORM_ANDROID || LNV_PLATFORM_LINUX */
