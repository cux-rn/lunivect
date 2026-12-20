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
#define LNV_GLX_PBUFFER_BIT                  0x00000004
#define LNV_GLX_RGBA_BIT                     0x00000001
#define LNV_GLX_RED_SIZE                     8
#define LNV_GLX_GREEN_SIZE                   9
#define LNV_GLX_BLUE_SIZE                    10
#define LNV_GLX_ALPHA_SIZE                   11
#define LNV_GLX_PBUFFER_WIDTH                0x8041
#define LNV_GLX_PBUFFER_HEIGHT               0x8040
#define LNV_GLX_CONTEXT_MAJOR_VERSION_ARB    0x2091
#define LNV_GLX_CONTEXT_MINOR_VERSION_ARB    0x2092
#define LNV_GLX_CONTEXT_PROFILE_MASK_ARB     0x9126
#define LNV_GLX_CONTEXT_CORE_PROFILE_BIT_ARB 0x00000001

typedef LnvXDisplay (*PfnXOpenDisplay)(const char *name);
typedef int (*PfnXCloseDisplay)(LnvXDisplay dpy);
typedef int (*PfnXDefaultScreen)(LnvXDisplay dpy);
typedef int (*PfnXFree)(void *data);
typedef LnvGLXFBConfig *(*PfnGlxChooseFBConfig)(LnvXDisplay dpy, int screen, const int *attrib_list, int *nelements);
typedef LnvXID (*PfnGlxCreatePbuffer)(LnvXDisplay dpy, LnvGLXFBConfig config, const int *attrib_list);
typedef void (*PfnGlxDestroyPbuffer)(LnvXDisplay dpy, LnvXID pbuf);
typedef LnvGLXContext (*PfnGlxCreateContextAttribsARB)(LnvXDisplay dpy, LnvGLXFBConfig config,
                                                       LnvGLXContext share, int direct, const int *attrib_list);
typedef void (*PfnGlxDestroyContext)(LnvXDisplay dpy, LnvGLXContext ctx);
typedef int (*PfnXErrorHandler)(LnvXDisplay dpy, void *error_event);
typedef PfnXErrorHandler (*PfnXSetErrorHandler)(PfnXErrorHandler handler);
typedef int (*PfnXSync)(LnvXDisplay dpy, int discard);
typedef LnvGLXContext (*PfnGlxGetCurrentContext)(void);
typedef int (*PfnGlxMakeContextCurrent)(LnvXDisplay dpy, LnvXID draw, LnvXID read, LnvGLXContext ctx);
typedef void *(*PfnGlxGetProcAddress)(const unsigned char *procName);

static pthread_mutex_t g_glx_xerr_mu_ = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_glx_xerr_seen_ = 0;

static int gles3_glx_xerr_handler_(LnvXDisplay dpy, void *ev)
{
    (void)dpy;
    (void)ev;
    g_glx_xerr_seen_ = 1;
    return 0;
}

typedef struct LnvGlGlxCtx_ {
    LnvGlPlatformCtx_ base;
    const LnvAllocator *alloc;
    void *lib_gl;
    void *lib_x11;
    LnvXDisplay dpy;
    LnvXID pbuf;
    LnvGLXContext glx_ctx;
    PfnXCloseDisplay XCloseDisplay;
    PfnGlxDestroyPbuffer glXDestroyPbuffer;
    PfnGlxDestroyContext glXDestroyContext;
    PfnGlxMakeContextCurrent glXMakeContextCurrent;
    PfnGlxGetCurrentContext glXGetCurrentContext;
    PfnGlxGetProcAddress glXGetProcAddress;
} LnvGlGlxCtx_;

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
    return c->glXGetCurrentContext() == c->glx_ctx;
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

LnvResult lnv_gles3_ctx_create_glx_(LnvContext *ctx, uint32_t device_flags, LnvGlPlatformCtx_ **out_ctx)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvGlGlxCtx_ *c;
    PfnXOpenDisplay p_xopen = NULL;
    PfnXDefaultScreen p_xscreen = NULL;
    PfnXFree p_xfree = NULL;
    PfnXSetErrorHandler p_xseterr = NULL;
    PfnXSync p_xsync = NULL;
    PfnGlxChooseFBConfig p_choose_fb = NULL;
    PfnGlxCreatePbuffer p_create_pb = NULL;
    PfnGlxCreateContextAttribsARB p_create_attribs = NULL;
    LnvGLXFBConfig *fbc = NULL;
    int nfbc = 0;
    int xerr = 0;
    bool made_current = false;
    (void)device_flags;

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
        s = dlsym(c->lib_x11, "XFree"); memcpy(&p_xfree, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XSetErrorHandler"); memcpy(&p_xseterr, &s, sizeof(s));
        s = dlsym(c->lib_x11, "XSync"); memcpy(&p_xsync, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXChooseFBConfig"); memcpy(&p_choose_fb, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXCreatePbuffer"); memcpy(&p_create_pb, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXDestroyPbuffer"); memcpy(&c->glXDestroyPbuffer, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXDestroyContext"); memcpy(&c->glXDestroyContext, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXMakeContextCurrent"); memcpy(&c->glXMakeContextCurrent, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXGetCurrentContext"); memcpy(&c->glXGetCurrentContext, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXGetProcAddressARB");
        if (s == NULL) s = dlsym(c->lib_gl, "glXGetProcAddress");
        memcpy(&c->glXGetProcAddress, &s, sizeof(s));
    }
    if (!p_xopen || !c->XCloseDisplay || !p_xscreen || !p_xfree || !p_xseterr || !p_xsync ||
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

    {
        static const int k_fb[] = {
            LNV_GLX_RENDER_TYPE, LNV_GLX_RGBA_BIT,
            LNV_GLX_DRAWABLE_TYPE, LNV_GLX_PBUFFER_BIT,
            LNV_GLX_RED_SIZE, 8, LNV_GLX_GREEN_SIZE, 8, LNV_GLX_BLUE_SIZE, 8, LNV_GLX_ALPHA_SIZE, 8,
            0
        };
        fbc = p_choose_fb(c->dpy, p_xscreen(c->dpy), k_fb, &nfbc);
        if (fbc == NULL || nfbc < 1) {
            if (fbc != NULL) p_xfree(fbc);
            gles3_glx_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: no Pbuffer FBConfig");
        }
    }

    {
        void *s = c->glXGetProcAddress((const unsigned char *)"glXCreateContextAttribsARB");
        memcpy(&p_create_attribs, &s, sizeof(s));
    }
    if (p_create_attribs == NULL) {
        p_xfree(fbc);
        gles3_glx_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: glXCreateContextAttribsARB unavailable");
    }

    {
        static const int k_pb[] = {LNV_GLX_PBUFFER_WIDTH, 1, LNV_GLX_PBUFFER_HEIGHT, 1, 0};
        static const int k_ctx[] = {
            LNV_GLX_CONTEXT_MAJOR_VERSION_ARB, 3,
            LNV_GLX_CONTEXT_MINOR_VERSION_ARB, 3,
            LNV_GLX_CONTEXT_PROFILE_MASK_ARB, LNV_GLX_CONTEXT_CORE_PROFILE_BIT_ARB,
            0
        };
        PfnXErrorHandler prev_handler;
        /* Guard against Xlib's default error handler calling exit() if GL 3.3 Core is unsupported. */
        pthread_mutex_lock(&g_glx_xerr_mu_);
        g_glx_xerr_seen_ = 0;
        prev_handler = p_xseterr(gles3_glx_xerr_handler_);
        c->pbuf = p_create_pb(c->dpy, fbc[0], k_pb);
        if (c->pbuf != 0ul) {
            c->glx_ctx = p_create_attribs(c->dpy, fbc[0], NULL, 1, k_ctx);
        }
        p_xsync(c->dpy, 0);
        if (!g_glx_xerr_seen_ && c->pbuf != 0ul && c->glx_ctx != NULL) {
            made_current = gles3_glx_make_current_(&c->base);
            p_xsync(c->dpy, 0);
        }
        xerr = g_glx_xerr_seen_;
        (void)p_xseterr(prev_handler);
        pthread_mutex_unlock(&g_glx_xerr_mu_);
    }
    p_xfree(fbc);
    if (xerr != 0 || c->pbuf == 0ul || c->glx_ctx == NULL || !made_current) {
        gles3_glx_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: failed to create OpenGL 3.3 Core context");
    }

    *out_ctx = &c->base;
    return LNV_OK;
}

#endif /* LNV_PLATFORM_LINUX */
