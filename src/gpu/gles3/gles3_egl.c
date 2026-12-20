/*
 * Lunivect GPU - EGL 1.4/1.5 offscreen context creation for Android and Linux (ADR-0020 §2.2).
 * SPDX-License-Identifier: MIT
 *
 * Dynamically loads libEGL and libGLESv2 via dlopen (zero link-time dependency).
 */
#include "gles3_gl_defs.h"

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

#define LNV_EGL_NONE                  0x3038
#define LNV_EGL_RED_SIZE              0x3024
#define LNV_EGL_GREEN_SIZE            0x3023
#define LNV_EGL_BLUE_SIZE             0x3022
#define LNV_EGL_ALPHA_SIZE            0x3021
#define LNV_EGL_SURFACE_TYPE          0x3033
#define LNV_EGL_PBUFFER_BIT           0x0001
#define LNV_EGL_RENDERABLE_TYPE       0x3040
#define LNV_EGL_OPENGL_ES2_BIT        0x0004
#define LNV_EGL_OPENGL_ES3_BIT        0x0040
#define LNV_EGL_WIDTH                 0x3057
#define LNV_EGL_HEIGHT                0x3056
#define LNV_EGL_CONTEXT_CLIENT_VERSION 0x3098
#define LNV_EGL_CONTEXT_MAJOR_VERSION  0x3098
#define LNV_EGL_CONTEXT_MINOR_VERSION  0x30FB
#define LNV_EGL_OPENGL_ES_API         0x30A0
#define LNV_EGL_EXTENSIONS            0x3055
#define LNV_EGL_PLATFORM_SURFACELESS_MESA 0x31DD

typedef LnvEGLDisplay (*PfnEglGetDisplay)(void *native_display);
typedef LnvEGLDisplay (*PfnEglGetPlatformDisplay)(LnvEGLenum platform, void *native_display, const void *attribs);
typedef LnvEGLBoolean (*PfnEglInitialize)(LnvEGLDisplay dpy, LnvEGLint *major, LnvEGLint *minor);
typedef LnvEGLBoolean (*PfnEglTerminate)(LnvEGLDisplay dpy);
typedef const char *(*PfnEglQueryString)(LnvEGLDisplay dpy, LnvEGLint name);
typedef LnvEGLBoolean (*PfnEglBindAPI)(LnvEGLenum api);
typedef LnvEGLBoolean (*PfnEglChooseConfig)(LnvEGLDisplay dpy, const LnvEGLint *attrib_list, LnvEGLConfig *configs,
                                            LnvEGLint config_size, LnvEGLint *num_config);
typedef LnvEGLSurface (*PfnEglCreatePbufferSurface)(LnvEGLDisplay dpy, LnvEGLConfig config, const LnvEGLint *attrib_list);
typedef LnvEGLBoolean (*PfnEglDestroySurface)(LnvEGLDisplay dpy, LnvEGLSurface surface);
typedef LnvEGLContext (*PfnEglCreateContext)(LnvEGLDisplay dpy, LnvEGLConfig config, LnvEGLContext share_context,
                                             const LnvEGLint *attrib_list);
typedef LnvEGLBoolean (*PfnEglDestroyContext)(LnvEGLDisplay dpy, LnvEGLContext ctx);
typedef LnvEGLBoolean (*PfnEglMakeCurrent)(LnvEGLDisplay dpy, LnvEGLSurface draw, LnvEGLSurface read, LnvEGLContext ctx);
typedef LnvEGLContext (*PfnEglGetCurrentContext)(void);
typedef void *(*PfnEglGetProcAddress)(const char *procname);
typedef LnvEGLint (*PfnEglGetError)(void);

typedef struct LnvEglDisplayRef_ {
    LnvEGLDisplay dpy;
    int refs;
} LnvEglDisplayRef_;

static pthread_mutex_t g_egl_dpy_mu_ = PTHREAD_MUTEX_INITIALIZER;
static LnvEglDisplayRef_ g_egl_dpy_refs_[16];

static bool gles3_egl_dpy_acquire_(LnvEGLDisplay dpy, PfnEglInitialize p_init)
{
    size_t i;
    LnvEGLint maj = 0, min = 0;
    if (dpy == LNV_EGL_NO_DISPLAY) return false;
    /* Call eglInitialize outside g_egl_dpy_mu_ to avoid lock-order inversion with EGL/XCB internals;
     * per EGL 1.4/1.5 spec, eglInitialize on an already-initialized display is idempotent. */
    if (p_init(dpy, &maj, &min) != LNV_EGL_TRUE) return false;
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
    LnvEGLDisplay dpy;
    bool dpy_acquired;
    LnvEGLSurface surf;
    LnvEGLContext egl_ctx;
    PfnEglDestroySurface eglDestroySurface;
    PfnEglDestroyContext eglDestroyContext;
    PfnEglMakeCurrent eglMakeCurrent;
    PfnEglGetCurrentContext eglGetCurrentContext;
    PfnEglGetProcAddress eglGetProcAddress;
} LnvGlEglCtx_;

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
    return c->eglGetCurrentContext() == c->egl_ctx;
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

LnvResult lnv_gles3_ctx_create_egl_(LnvContext *ctx, uint32_t device_flags, LnvGlPlatformCtx_ **out_ctx)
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
    PfnEglGetError p_get_err = NULL;
    LnvEGLConfig cfg = NULL;
    LnvEGLint num_cfg = 0;
    const char *dpy_exts = NULL;
    const char *client_exts = NULL;
    bool surfaceless = false;
    bool initialized = false;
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
        s = gles3_egl_dlsym_(c->lib_egl, "eglDestroySurface"); memcpy(&c->eglDestroySurface, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglCreateContext"); memcpy(&p_create_ctx, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglDestroyContext"); memcpy(&c->eglDestroyContext, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglMakeCurrent"); memcpy(&c->eglMakeCurrent, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglGetCurrentContext"); memcpy(&c->eglGetCurrentContext, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglGetProcAddress"); memcpy(&c->eglGetProcAddress, &s, sizeof(s));
        s = gles3_egl_dlsym_(c->lib_egl, "eglGetError"); memcpy(&p_get_err, &s, sizeof(s));
    }
    if (!p_get_dpy || !p_init || !p_choose_cfg || !p_create_ctx || !c->eglDestroyContext ||
        !c->eglMakeCurrent || !c->eglGetCurrentContext || !c->eglGetProcAddress) {
        gles3_egl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: missing core EGL symbols");
    }

    if (p_query_str != NULL) {
        client_exts = p_query_str(LNV_EGL_NO_DISPLAY, LNV_EGL_EXTENSIONS);
    }

    /* On headless Linux (CI without X11/Wayland), prefer surfaceless Mesa display if available and software requested,
     * or fall back to it when EGL_DEFAULT_DISPLAY fails to initialize. */
    if (gles3_egl_has_ext_(client_exts, "EGL_MESA_platform_surfaceless")) {
        void *s = c->eglGetProcAddress("eglGetPlatformDisplayEXT");
        if (s == NULL) s = gles3_egl_dlsym_(c->lib_egl, "eglGetPlatformDisplay");
        memcpy(&p_get_plat_dpy, &s, sizeof(s));
    }

#if defined(LNV_PLATFORM_LINUX)
    if ((device_flags & LNV_GPU_DEVICE_SOFTWARE) != 0u && p_get_plat_dpy != NULL) {
        c->dpy = p_get_plat_dpy(LNV_EGL_PLATFORM_SURFACELESS_MESA, LNV_EGL_DEFAULT_DISPLAY, NULL);
        if (gles3_egl_dpy_acquire_(c->dpy, p_init)) {
            c->dpy_acquired = true;
            initialized = true;
        } else {
            c->dpy = LNV_EGL_NO_DISPLAY;
        }
    }
#endif
    if (!initialized) {
        c->dpy = p_get_dpy(LNV_EGL_DEFAULT_DISPLAY);
        if (gles3_egl_dpy_acquire_(c->dpy, p_init)) {
            c->dpy_acquired = true;
            initialized = true;
        } else {
            c->dpy = LNV_EGL_NO_DISPLAY;
        }
    }
    if (!initialized && p_get_plat_dpy != NULL) {
        c->dpy = p_get_plat_dpy(LNV_EGL_PLATFORM_SURFACELESS_MESA, LNV_EGL_DEFAULT_DISPLAY, NULL);
        if (gles3_egl_dpy_acquire_(c->dpy, p_init)) {
            c->dpy_acquired = true;
            initialized = true;
        } else {
            c->dpy = LNV_EGL_NO_DISPLAY;
        }
    }
    if (!initialized) {
        gles3_egl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: eglInitialize failed");
    }

    if (p_bind_api != NULL) (void)p_bind_api(LNV_EGL_OPENGL_ES_API);
    if (p_query_str != NULL) dpy_exts = p_query_str(c->dpy, LNV_EGL_EXTENSIONS);
    surfaceless = gles3_egl_has_ext_(dpy_exts, "EGL_KHR_surfaceless_context");

    /* Choose an ES3-capable config (fall back to ES2 bit for EGL 1.4 drivers that still create ES 3.0 contexts). */
    {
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
        if (!p_choose_cfg(c->dpy, k_es3_pb, &cfg, 1, &num_cfg) || num_cfg < 1) {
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
    }

    if (!surfaceless) {
        static const LnvEGLint k_pb_attribs[] = {LNV_EGL_WIDTH, 1, LNV_EGL_HEIGHT, 1, LNV_EGL_NONE};
        if (p_create_pb == NULL) {
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: missing eglCreatePbufferSurface");
        }
        c->surf = p_create_pb(c->dpy, cfg, k_pb_attribs);
        if (c->surf == LNV_EGL_NO_SURFACE) {
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: eglCreatePbufferSurface failed (0x%x)",
                                    p_get_err ? (unsigned)p_get_err() : 0u);
        }
    }

    {
        static const LnvEGLint k_ctx_attribs[] = {LNV_EGL_CONTEXT_CLIENT_VERSION, 3, LNV_EGL_NONE};
        c->egl_ctx = p_create_ctx(c->dpy, cfg, LNV_EGL_NO_CONTEXT, k_ctx_attribs);
        if (c->egl_ctx == LNV_EGL_NO_CONTEXT) {
            gles3_egl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: eglCreateContext(ES 3) failed (0x%x)",
                                    p_get_err ? (unsigned)p_get_err() : 0u);
        }
    }

    if (!gles3_egl_make_current_(&c->base)) {
        gles3_egl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 EGL: eglMakeCurrent failed (0x%x)",
                                p_get_err ? (unsigned)p_get_err() : 0u);
    }

    *out_ctx = &c->base;
    return LNV_OK;
}

#endif /* LNV_PLATFORM_ANDROID || LNV_PLATFORM_LINUX */
