/*
 * Lunivect GPU - GLX 1.4 Desktop OpenGL 3.3 Core offscreen context fallback for Linux X11 (ADR-0020 §2.2).
 * SPDX-License-Identifier: MIT
 *
 * Dynamically loads libGL.so.1 and libX11.so.6 via dlopen (zero link-time dependency).
 */
#include "gles3_gl_defs.h"

#if defined(LNV_PLATFORM_LINUX)

#include <dlfcn.h>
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
typedef int (*PfnGlxMakeContextCurrent)(LnvXDisplay dpy, LnvXID draw, LnvXID read, LnvGLXContext ctx);
typedef void (*PfnGlxSwapBuffers)(LnvXDisplay dpy, LnvXID drawable);
typedef void *(*PfnGlxGetProcAddress)(const unsigned char *procName);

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
    PfnGlxSwapBuffers glXSwapBuffers;
    PfnGlxGetProcAddress glXGetProcAddress;
} LnvGlGlxCtx_;

typedef struct LnvGlGlxSc_ {
    LnvXID xwin;
    uint32_t width;
    uint32_t height;
} LnvGlGlxSc_;

static LnvResult gles3_glx_sc_create_(LnvGlPlatformCtx_ *base, LnvContext *ctx, const LnvNativeSurface *surface,
                                      uint32_t width, uint32_t height, void **out_sc)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    LnvGlGlxSc_ *sc;
    *out_sc = NULL;
    if (surface == NULL || surface->kind != LNV_NATIVE_SURFACE_XLIB || surface->window_id == 0u ||
        c->glXSwapBuffers == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX swapchain requires XLIB Window surface");
    }
    sc = (LnvGlGlxSc_ *)lnv_alloc(c->alloc, sizeof(*sc), LNV_ALIGNOF(LnvGlGlxSc_));
    if (sc == NULL) return LNV_ERR_OUT_OF_MEMORY;
    sc->xwin = (LnvXID)surface->window_id;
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
    if (c->dpy != NULL && c->glXMakeContextCurrent != NULL) {
        c->glXMakeContextCurrent(c->dpy, c->pbuf, c->pbuf, c->glx_ctx);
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

static bool gles3_glx_sc_make_current_(LnvGlPlatformCtx_ *base, void *sc_ptr)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    LnvGlGlxSc_ *sc = (LnvGlGlxSc_ *)sc_ptr;
    if (c == NULL || sc == NULL || c->glXMakeContextCurrent == NULL) return false;
    return c->glXMakeContextCurrent(c->dpy, sc->xwin, sc->xwin, c->glx_ctx) != 0;
}

static LnvResult gles3_glx_sc_present_(LnvGlPlatformCtx_ *base, LnvContext *ctx, void *sc_ptr)
{
    LnvGlGlxCtx_ *c = (LnvGlGlxCtx_ *)base;
    LnvGlGlxSc_ *sc = (LnvGlGlxSc_ *)sc_ptr;
    (void)ctx;
    if (c == NULL || sc == NULL || c->glXSwapBuffers == NULL) return LNV_ERR_INVALID_ARGUMENT;
    c->glXSwapBuffers(c->dpy, sc->xwin);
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
        if (c->glXMakeContextCurrent != NULL) c->glXMakeContextCurrent(c->dpy, 0ul, 0ul, NULL);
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
    PfnGlxChooseFBConfig p_choose_fb = NULL;
    PfnGlxCreatePbuffer p_create_pb = NULL;
    PfnGlxCreateContextAttribsARB p_create_attribs = NULL;
    LnvGLXFBConfig *fbc = NULL;
    int nfbc = 0;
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
    c->base.make_current = gles3_glx_make_current_;
    c->base.swapchain_create = gles3_glx_sc_create_;
    c->base.swapchain_destroy = gles3_glx_sc_destroy_;
    c->base.swapchain_resize = gles3_glx_sc_resize_;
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
        s = dlsym(c->lib_x11, "XFree"); memcpy(&p_xfree, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXChooseFBConfig"); memcpy(&p_choose_fb, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXCreatePbuffer"); memcpy(&p_create_pb, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXDestroyPbuffer"); memcpy(&c->glXDestroyPbuffer, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXDestroyContext"); memcpy(&c->glXDestroyContext, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXMakeContextCurrent"); memcpy(&c->glXMakeContextCurrent, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXSwapBuffers"); memcpy(&c->glXSwapBuffers, &s, sizeof(s));
        s = dlsym(c->lib_gl, "glXGetProcAddressARB");
        if (s == NULL) s = dlsym(c->lib_gl, "glXGetProcAddress");
        memcpy(&c->glXGetProcAddress, &s, sizeof(s));
    }
    if (!p_xopen || !c->XCloseDisplay || !p_xscreen || !p_xfree || !p_choose_fb || !p_create_pb ||
        !c->glXDestroyPbuffer || !c->glXDestroyContext || !c->glXMakeContextCurrent || !c->glXGetProcAddress) {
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
        c->pbuf = p_create_pb(c->dpy, fbc[0], k_pb);
        if (c->pbuf != 0ul) {
            c->glx_ctx = p_create_attribs(c->dpy, fbc[0], NULL, 1, k_ctx);
        }
    }
    p_xfree(fbc);
    if (c->pbuf == 0ul || c->glx_ctx == NULL || !gles3_glx_make_current_(&c->base)) {
        gles3_glx_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 GLX: failed to create OpenGL 3.3 Core context");
    }

    *out_ctx = &c->base;
    return LNV_OK;
}

#endif /* LNV_PLATFORM_LINUX */
