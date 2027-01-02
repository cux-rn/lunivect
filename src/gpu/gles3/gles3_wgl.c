/*
 * Lunivect GPU - WGL Desktop OpenGL 3.3 Core offscreen context for Windows (ADR-0020 §2.2).
 * SPDX-License-Identifier: MIT
 *
 * Loads opengl32.dll via LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32) (KI-066) with zero
 * link-time dependency on opengl32.lib.
 */
#include "gles3_gl_defs.h"

#if defined(LNV_PLATFORM_WINDOWS)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string.h>

#define LNV_WGL_CONTEXT_MAJOR_VERSION_ARB    0x2091
#define LNV_WGL_CONTEXT_MINOR_VERSION_ARB    0x2092
#define LNV_WGL_CONTEXT_FLAGS_ARB            0x2094
#define LNV_WGL_CONTEXT_PROFILE_MASK_ARB     0x9126
#define LNV_WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x00000001
#define LNV_WGL_CONTEXT_ROBUST_ACCESS_BIT_ARB 0x00000004
#define LNV_WGL_CONTEXT_RESET_NOTIFICATION_STRATEGY_ARB 0x8256
#define LNV_WGL_LOSE_CONTEXT_ON_RESET_ARB    0x8252

#define LNV_WGL_DRAW_TO_WINDOW_ARB           0x2001
#define LNV_WGL_SUPPORT_OPENGL_ARB           0x2010
#define LNV_WGL_DOUBLE_BUFFER_ARB            0x2011
#define LNV_WGL_PIXEL_TYPE_ARB               0x2013
#define LNV_WGL_COLOR_BITS_ARB               0x2014
#define LNV_WGL_DEPTH_BITS_ARB               0x2022
#define LNV_WGL_STENCIL_BITS_ARB             0x2023
#define LNV_WGL_TYPE_RGBA_ARB                0x202B
#define LNV_WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB 0x20A9

typedef HGLRC (WINAPI *PfnWglCreateContext)(HDC);
typedef BOOL (WINAPI *PfnWglDeleteContext)(HGLRC);
typedef BOOL (WINAPI *PfnWglMakeCurrent)(HDC, HGLRC);
typedef HGLRC (WINAPI *PfnWglGetCurrentContext)(void);
typedef HDC (WINAPI *PfnWglGetCurrentDC)(void);
typedef PROC (WINAPI *PfnWglGetProcAddress)(LPCSTR);
typedef HGLRC (WINAPI *PfnWglCreateContextAttribsARB)(HDC, HGLRC, const int *);
typedef const char *(WINAPI *PfnWglGetExtensionsStringARB)(HDC);
typedef BOOL (WINAPI *PfnWglChoosePixelFormatARB)(HDC, const int *, const FLOAT *, UINT, int *, UINT *);
typedef BOOL (WINAPI *PfnWglGetPixelFormatAttribivARB)(HDC, int, int, UINT, const int *, int *);
typedef BOOL (WINAPI *PfnWglSwapIntervalEXT)(int);

static bool gles3_wgl_has_ext_(const char *exts, const char *needle)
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

typedef struct LnvGlWglCtx_ {
    LnvGlPlatformCtx_ base;
    const LnvAllocator *alloc;
    HMODULE dll;
    HWND hwnd;
    HDC hdc;
    HGLRC hglrc;
    PfnWglDeleteContext wglDeleteContext;
    PfnWglMakeCurrent wglMakeCurrent;
    PfnWglGetCurrentContext wglGetCurrentContext;
    PfnWglGetCurrentDC wglGetCurrentDC;
    PfnWglGetProcAddress wglGetProcAddress;
    PfnWglChoosePixelFormatARB wglChoosePixelFormatARB;
    PfnWglGetPixelFormatAttribivARB wglGetPixelFormatAttribivARB;
    PfnWglSwapIntervalEXT wglSwapIntervalEXT;
} LnvGlWglCtx_;

static void *gles3_wgl_get_proc_(const char *name, void *user)
{
    LnvGlWglCtx_ *c = (LnvGlWglCtx_ *)user;
    void *p = NULL;
    if (c->wglGetProcAddress != NULL) {
        PROC gp = c->wglGetProcAddress(name);
        uintptr_t v = (uintptr_t)gp;
        if (v != 0u && v != 1u && v != 2u && v != 3u && v != (uintptr_t)-1) {
            memcpy(&p, &gp, sizeof(p));
        }
    }
    if (p == NULL && c->dll != NULL) {
        FARPROC fp = GetProcAddress(c->dll, name);
        memcpy(&p, &fp, sizeof(p));
    }
    return p;
}

static bool gles3_wgl_is_current_(LnvGlPlatformCtx_ *base)
{
    LnvGlWglCtx_ *c = (LnvGlWglCtx_ *)base;
    if (c == NULL || c->hglrc == NULL || c->wglGetCurrentContext == NULL) return false;
    if (c->wglGetCurrentContext() != c->hglrc) return false;
    if (c->wglGetCurrentDC != NULL && c->wglGetCurrentDC() != c->hdc) return false;
    return true;
}

static bool gles3_wgl_make_current_(LnvGlPlatformCtx_ *base)
{
    LnvGlWglCtx_ *c = (LnvGlWglCtx_ *)base;
    if (c == NULL || c->wglMakeCurrent == NULL) return false;
    return c->wglMakeCurrent(c->hdc, c->hglrc) != FALSE;
}

typedef struct LnvGlWglSc_ {
    HWND hwnd;
    HDC hdc;
    uint32_t width;
    uint32_t height;
} LnvGlWglSc_;

static LnvResult gles3_wgl_sc_create_(LnvGlPlatformCtx_ *base, LnvContext *ctx, const LnvNativeSurface *surface,
                                      uint32_t width, uint32_t height, bool srgb, bool premul, void **out_sc)
{
    LnvGlWglCtx_ *c = (LnvGlWglCtx_ *)base;
    LnvGlWglSc_ *sc;
    HWND hwnd;
    HDC hdc;
    int existing_pf;
    *out_sc = NULL;
    if (premul) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 WGL swapchain: premultiplied transparent swapchains are unsupported on WGL");
    }
    if (surface == NULL || surface->kind != LNV_NATIVE_SURFACE_WIN32 || surface->window == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL swapchain requires WIN32 HWND surface");
    }
    if (srgb && !c->base.has_srgb_swapchain) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 WGL swapchain: driver lacks WGL_ARB_framebuffer_sRGB");
    }
    hwnd = (HWND)surface->window;
    if (!IsWindow(hwnd)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "GLES3 WGL swapchain: invalid HWND");
    }
    hdc = GetDC(hwnd);
    if (hdc == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_IO, "GLES3 WGL swapchain: GetDC failed");
    }
    existing_pf = GetPixelFormat(hdc);
    if (existing_pf == 0) {
        PIXELFORMATDESCRIPTOR pfd;
        int pf = 0;
        memset(&pfd, 0, sizeof(pfd));
        if (srgb && c->wglChoosePixelFormatARB != NULL) {
            static const int k_srgb_pf[] = {
                LNV_WGL_DRAW_TO_WINDOW_ARB, 1,
                LNV_WGL_SUPPORT_OPENGL_ARB, 1,
                LNV_WGL_DOUBLE_BUFFER_ARB, 1,
                LNV_WGL_PIXEL_TYPE_ARB, LNV_WGL_TYPE_RGBA_ARB,
                LNV_WGL_COLOR_BITS_ARB, 32,
                LNV_WGL_DEPTH_BITS_ARB, 24,
                LNV_WGL_STENCIL_BITS_ARB, 8,
                LNV_WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB, 1,
                0
            };
            UINT nfmt = 0u;
            if (!c->wglChoosePixelFormatARB(hdc, k_srgb_pf, NULL, 1u, &pf, &nfmt) || nfmt == 0u || pf == 0) {
                ReleaseDC(hwnd, hdc);
                return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                        "GLES3 WGL swapchain: no sRGB-capable OpenGL pixel format");
            }
            DescribePixelFormat(hdc, pf, (UINT)sizeof(pfd), &pfd);
            if (!SetPixelFormat(hdc, pf, &pfd)) {
                ReleaseDC(hwnd, hdc);
                return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                        "GLES3 WGL swapchain: SetPixelFormat(sRGB) failed");
            }
        } else {
            pfd.nSize = (WORD)sizeof(pfd);
            pfd.nVersion = 1;
            pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
            pfd.iPixelType = PFD_TYPE_RGBA;
            pfd.cColorBits = 32;
            pfd.cDepthBits = 24;
            pfd.cStencilBits = 8;
            pfd.iLayerType = PFD_MAIN_PLANE;
            pf = ChoosePixelFormat(hdc, &pfd);
            if (pf == 0 || !SetPixelFormat(hdc, pf, &pfd)) {
                ReleaseDC(hwnd, hdc);
                return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL swapchain: SetPixelFormat failed");
            }
        }
    } else if (srgb) {
        int attr = LNV_WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB;
        int val = 0;
        if (c->wglGetPixelFormatAttribivARB == NULL ||
            !c->wglGetPixelFormatAttribivARB(hdc, existing_pf, 0, 1u, &attr, &val) || val == 0) {
            ReleaseDC(hwnd, hdc);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 WGL swapchain: existing HWND pixel format is not sRGB-capable");
        }
    }

    /* Validate compatibility by test-binding immediately, and configure FIFO VSync (swap interval = 1). */
    if (!c->wglMakeCurrent(hdc, c->hglrc)) {
        DWORD err = GetLastError();
        (void)c->wglMakeCurrent(c->hdc, c->hglrc);
        ReleaseDC(hwnd, hdc);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 WGL swapchain: HWND pixel format incompatible with OpenGL 3.3 Core (err=%lu)",
                                (unsigned long)err);
    }
    if (c->wglSwapIntervalEXT != NULL) {
        (void)c->wglSwapIntervalEXT(1);
    }
    (void)c->wglMakeCurrent(c->hdc, c->hglrc);

    sc = (LnvGlWglSc_ *)lnv_alloc(c->alloc, sizeof(*sc), LNV_ALIGNOF(LnvGlWglSc_));
    if (sc == NULL) {
        ReleaseDC(hwnd, hdc);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    sc->hwnd = hwnd;
    sc->hdc = hdc;
    sc->width = width;
    sc->height = height;
    *out_sc = sc;
    return LNV_OK;
}

static void gles3_wgl_sc_destroy_(LnvGlPlatformCtx_ *base, void *sc_ptr)
{
    LnvGlWglCtx_ *c = (LnvGlWglCtx_ *)base;
    LnvGlWglSc_ *sc = (LnvGlWglSc_ *)sc_ptr;
    if (sc == NULL) return;
    if (c->wglMakeCurrent != NULL && c->hdc != NULL && c->hglrc != NULL) {
        c->wglMakeCurrent(c->hdc, c->hglrc);
    }
    if (sc->hdc != NULL && sc->hwnd != NULL) ReleaseDC(sc->hwnd, sc->hdc);
    lnv_free(c->alloc, sc, sizeof(*sc), LNV_ALIGNOF(LnvGlWglSc_));
}

static LnvResult gles3_wgl_sc_resize_(LnvGlPlatformCtx_ *base, void *sc_ptr, uint32_t width, uint32_t height)
{
    LnvGlWglSc_ *sc = (LnvGlWglSc_ *)sc_ptr;
    (void)base;
    if (sc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    sc->width = width;
    sc->height = height;
    return LNV_OK;
}

static bool gles3_wgl_sc_query_size_(LnvGlPlatformCtx_ *base, void *sc_ptr, uint32_t *out_w, uint32_t *out_h)
{
    LnvGlWglSc_ *sc = (LnvGlWglSc_ *)sc_ptr;
    RECT rc;
    (void)base;
    if (sc == NULL) return false;
    if (sc->hwnd != NULL && GetClientRect(sc->hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
        *out_w = (uint32_t)(rc.right - rc.left);
        *out_h = (uint32_t)(rc.bottom - rc.top);
        return true;
    }
    *out_w = sc->width;
    *out_h = sc->height;
    return true;
}

static LnvResult gles3_wgl_sc_make_current_(LnvGlPlatformCtx_ *base, LnvContext *ctx, void *sc_ptr)
{
    LnvGlWglCtx_ *c = (LnvGlWglCtx_ *)base;
    LnvGlWglSc_ *sc = (LnvGlWglSc_ *)sc_ptr;
    if (c == NULL || sc == NULL || c->wglMakeCurrent == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!IsWindow(sc->hwnd)) {
        return lnv_context_fail(ctx, LNV_ERR_BUSY, "GLES3 WGL: swapchain HWND is no longer valid");
    }
    if (!c->wglMakeCurrent(sc->hdc, c->hglrc)) {
        return lnv_context_fail(ctx, LNV_ERR_BUSY, "GLES3 WGL: wglMakeCurrent(window) failed (err=%lu)",
                                (unsigned long)GetLastError());
    }
    return LNV_OK;
}

static LnvResult gles3_wgl_sc_present_(LnvGlPlatformCtx_ *base, LnvContext *ctx, void *sc_ptr)
{
    LnvGlWglSc_ *sc = (LnvGlWglSc_ *)sc_ptr;
    (void)base;
    if (sc == NULL || sc->hdc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!IsWindow(sc->hwnd)) {
        return lnv_context_fail(ctx, LNV_ERR_BUSY, "GLES3 WGL: swapchain HWND closed before SwapBuffers");
    }
    if (!SwapBuffers(sc->hdc)) {
        return lnv_context_fail(ctx, LNV_ERR_BUSY, "GLES3 WGL: SwapBuffers failed (err=%lu)",
                                (unsigned long)GetLastError());
    }
    return LNV_OK;
}

static void gles3_wgl_destroy_(LnvGlPlatformCtx_ *base)
{
    LnvGlWglCtx_ *c = (LnvGlWglCtx_ *)base;
    const LnvAllocator *alloc;
    if (c == NULL) return;
    alloc = c->alloc;
    /* Only unbind when our context is currently bound on this thread. */
    if (c->hglrc != NULL && c->wglGetCurrentContext != NULL &&
        c->wglGetCurrentContext() == c->hglrc && c->wglMakeCurrent != NULL) {
        c->wglMakeCurrent(NULL, NULL);
    }
    if (c->hglrc != NULL && c->wglDeleteContext != NULL) c->wglDeleteContext(c->hglrc);
    if (c->hdc != NULL && c->hwnd != NULL) ReleaseDC(c->hwnd, c->hdc);
    if (c->hwnd != NULL) DestroyWindow(c->hwnd);
    if (c->dll != NULL) FreeLibrary(c->dll);
    lnv_free(alloc, c, sizeof(*c), LNV_ALIGNOF(LnvGlWglCtx_));
}

LnvResult lnv_gles3_ctx_create_wgl_(LnvContext *ctx, uint32_t device_flags, LnvGlPlatformCtx_ **out_ctx)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvGlWglCtx_ *c;
    PfnWglCreateContext p_create = NULL;
    PfnWglCreateContextAttribsARB p_create_attribs = NULL;
    PIXELFORMATDESCRIPTOR pfd;
    int pf;
    HGLRC boot = NULL;
    (void)device_flags;

    *out_ctx = NULL;
    c = (LnvGlWglCtx_ *)lnv_alloc(alloc, sizeof(*c), LNV_ALIGNOF(LnvGlWglCtx_));
    if (c == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(c, 0, sizeof(*c));
    c->alloc = alloc;
    c->base.is_es = false;
    c->base.get_proc = gles3_wgl_get_proc_;
    c->base.get_proc_user = c;
    c->base.destroy = gles3_wgl_destroy_;
    c->base.is_current = gles3_wgl_is_current_;
    c->base.make_current = gles3_wgl_make_current_;
    c->base.swapchain_create = gles3_wgl_sc_create_;
    c->base.swapchain_destroy = gles3_wgl_sc_destroy_;
    c->base.swapchain_resize = gles3_wgl_sc_resize_;
    c->base.swapchain_query_size = gles3_wgl_sc_query_size_;
    c->base.swapchain_make_current = gles3_wgl_sc_make_current_;
    c->base.swapchain_present = gles3_wgl_sc_present_;

    c->dll = LoadLibraryExW(L"opengl32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (c->dll == NULL) {
        gles3_wgl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL: failed to load system opengl32.dll");
    }

    {
        FARPROC fp;
        fp = GetProcAddress(c->dll, "wglCreateContext"); memcpy(&p_create, &fp, sizeof(fp));
        fp = GetProcAddress(c->dll, "wglDeleteContext"); memcpy(&c->wglDeleteContext, &fp, sizeof(fp));
        fp = GetProcAddress(c->dll, "wglMakeCurrent"); memcpy(&c->wglMakeCurrent, &fp, sizeof(fp));
        fp = GetProcAddress(c->dll, "wglGetCurrentContext"); memcpy(&c->wglGetCurrentContext, &fp, sizeof(fp));
        fp = GetProcAddress(c->dll, "wglGetCurrentDC"); memcpy(&c->wglGetCurrentDC, &fp, sizeof(fp));
        fp = GetProcAddress(c->dll, "wglGetProcAddress"); memcpy(&c->wglGetProcAddress, &fp, sizeof(fp));
    }
    if (!p_create || !c->wglDeleteContext || !c->wglMakeCurrent || !c->wglGetCurrentContext || !c->wglGetProcAddress) {
        gles3_wgl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL: missing core WGL symbols");
    }

    /* Hidden dummy window with CS_OWNDC-compatible STATIC class for offscreen WGL context. */
    c->hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (c->hwnd == NULL) {
        gles3_wgl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL: CreateWindowExW failed");
    }
    c->hdc = GetDC(c->hwnd);
    if (c->hdc == NULL) {
        gles3_wgl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL: GetDC failed");
    }

    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = (WORD)sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;
    pf = ChoosePixelFormat(c->hdc, &pfd);
    if (pf == 0 || !SetPixelFormat(c->hdc, pf, &pfd)) {
        gles3_wgl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL: SetPixelFormat failed");
    }

    boot = p_create(c->hdc);
    if (boot == NULL || !c->wglMakeCurrent(c->hdc, boot)) {
        if (boot != NULL) c->wglDeleteContext(boot);
        gles3_wgl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL: bootstrap context creation failed");
    }

    {
        PfnWglGetExtensionsStringARB p_get_exts = NULL;
        const char *wgl_exts = NULL;
        void *s;
        s = gles3_wgl_get_proc_("wglCreateContextAttribsARB", c); memcpy(&p_create_attribs, &s, sizeof(s));
        s = gles3_wgl_get_proc_("wglGetExtensionsStringARB", c); memcpy(&p_get_exts, &s, sizeof(s));
        s = gles3_wgl_get_proc_("wglChoosePixelFormatARB", c); memcpy(&c->wglChoosePixelFormatARB, &s, sizeof(s));
        s = gles3_wgl_get_proc_("wglGetPixelFormatAttribivARB", c); memcpy(&c->wglGetPixelFormatAttribivARB, &s, sizeof(s));
        s = gles3_wgl_get_proc_("wglSwapIntervalEXT", c); memcpy(&c->wglSwapIntervalEXT, &s, sizeof(s));
        if (p_get_exts != NULL) wgl_exts = p_get_exts(c->hdc);
        if (p_create_attribs == NULL) {
            c->wglMakeCurrent(NULL, NULL);
            c->wglDeleteContext(boot);
            gles3_wgl_destroy_(&c->base);
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 WGL: driver lacks WGL_ARB_create_context_profile (cannot create OpenGL 3.3 Core)");
        }
        c->base.has_srgb_swapchain = (c->wglChoosePixelFormatARB != NULL &&
                                      (gles3_wgl_has_ext_(wgl_exts, "WGL_ARB_framebuffer_sRGB") ||
                                       gles3_wgl_has_ext_(wgl_exts, "WGL_EXT_framebuffer_sRGB")));
        if (gles3_wgl_has_ext_(wgl_exts, "WGL_ARB_create_context_robustness")) {
            static const int k_attribs_rob[] = {
                LNV_WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
                LNV_WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                LNV_WGL_CONTEXT_PROFILE_MASK_ARB, LNV_WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                LNV_WGL_CONTEXT_FLAGS_ARB, LNV_WGL_CONTEXT_ROBUST_ACCESS_BIT_ARB,
                LNV_WGL_CONTEXT_RESET_NOTIFICATION_STRATEGY_ARB, LNV_WGL_LOSE_CONTEXT_ON_RESET_ARB,
                0
            };
            c->hglrc = p_create_attribs(c->hdc, NULL, k_attribs_rob);
            if (c->hglrc != NULL) c->base.has_robustness = true;
        }
        if (c->hglrc == NULL) {
            static const int k_attribs[] = {
                LNV_WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
                LNV_WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                LNV_WGL_CONTEXT_PROFILE_MASK_ARB, LNV_WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                0
            };
            c->hglrc = p_create_attribs(c->hdc, NULL, k_attribs);
        }
    }
    c->wglMakeCurrent(NULL, NULL);
    c->wglDeleteContext(boot);
    if (c->hglrc == NULL || !c->wglMakeCurrent(c->hdc, c->hglrc)) {
        gles3_wgl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 WGL: failed to create OpenGL 3.3 Core context");
    }

    *out_ctx = &c->base;
    return LNV_OK;
}

#endif /* LNV_PLATFORM_WINDOWS */
