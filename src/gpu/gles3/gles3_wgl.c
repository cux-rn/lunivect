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
#define LNV_WGL_CONTEXT_PROFILE_MASK_ARB     0x9126
#define LNV_WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x00000001

typedef HGLRC (WINAPI *PfnWglCreateContext)(HDC);
typedef BOOL (WINAPI *PfnWglDeleteContext)(HGLRC);
typedef BOOL (WINAPI *PfnWglMakeCurrent)(HDC, HGLRC);
typedef HGLRC (WINAPI *PfnWglGetCurrentContext)(void);
typedef PROC (WINAPI *PfnWglGetProcAddress)(LPCSTR);
typedef HGLRC (WINAPI *PfnWglCreateContextAttribsARB)(HDC, HGLRC, const int *);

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
    PfnWglGetProcAddress wglGetProcAddress;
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
    return c->wglGetCurrentContext() == c->hglrc;
}

static bool gles3_wgl_make_current_(LnvGlPlatformCtx_ *base)
{
    LnvGlWglCtx_ *c = (LnvGlWglCtx_ *)base;
    if (c == NULL || c->wglMakeCurrent == NULL) return false;
    return c->wglMakeCurrent(c->hdc, c->hglrc) != FALSE;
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
        PROC gp = c->wglGetProcAddress("wglCreateContextAttribsARB");
        uintptr_t v = (uintptr_t)gp;
        if (v != 0u && v != 1u && v != 2u && v != 3u && v != (uintptr_t)-1) {
            memcpy(&p_create_attribs, &gp, sizeof(gp));
        }
    }
    if (p_create_attribs == NULL) {
        c->wglMakeCurrent(NULL, NULL);
        c->wglDeleteContext(boot);
        gles3_wgl_destroy_(&c->base);
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 WGL: driver lacks WGL_ARB_create_context_profile (cannot create OpenGL 3.3 Core)");
    }

    {
        static const int k_attribs[] = {
            LNV_WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
            LNV_WGL_CONTEXT_MINOR_VERSION_ARB, 3,
            LNV_WGL_CONTEXT_PROFILE_MASK_ARB, LNV_WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
            0
        };
        c->hglrc = p_create_attribs(c->hdc, NULL, k_attribs);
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
