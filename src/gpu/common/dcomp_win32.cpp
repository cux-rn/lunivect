/*
 * Lunivect GPU - Windows DirectComposition helper (RFC-0030 §2 / §7).
 * SPDX-License-Identifier: MIT
 *
 * Dynamically loads dcomp.dll from System32 and binds an IDXGISwapChain1 created via
 * CreateSwapChainForComposition to an HWND bearing WS_EX_NOREDIRECTIONBITMAP. Whole-window
 * opacity is applied on the IDCompositionVisual (never via SetLayeredWindowAttributes).
 */
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include "dcomp_win32.h"
#define LNV_WIN32_OVERLAY_WANT_LOOKUP_ 1
#include "../../core/win32_overlay_bridge.h"

#include <dcomp.h>
#include <dxgi1_2.h>
#include <math.h>
#include <string.h>

typedef HRESULT(WINAPI *PfnDCompCreateDevice_)(IDXGIDevice *dxgiDevice, REFIID iid, void **dcompositionDevice);
typedef HRESULT(WINAPI *PfnDCompCreateDevice2_)(IUnknown *renderingDevice, REFIID iid, void **dcompositionDevice);

typedef struct LnvDCompApi_ {
    HMODULE mod;
    PfnDCompCreateDevice_ create_device;
    PfnDCompCreateDevice2_ create_device2;
    bool loaded;
} LnvDCompApi_;

static INIT_ONCE g_lnv_dcomp_once_ = INIT_ONCE_STATIC_INIT;
static LnvDCompApi_ g_lnv_dcomp_api_ = {NULL, NULL, NULL, false};

static BOOL CALLBACK lnv_dcomp_load_once_(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    HMODULE mod;
    FARPROC p1;
    FARPROC p2;
    LNV_UNUSED(once);
    LNV_UNUSED(param);
    LNV_UNUSED(ctx);
    mod = LoadLibraryExW(L"dcomp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (mod == NULL) {
        return TRUE;
    }
    p2 = GetProcAddress(mod, "DCompositionCreateDevice2");
    p1 = GetProcAddress(mod, "DCompositionCreateDevice");
    if (p2 == NULL && p1 == NULL) {
        FreeLibrary(mod);
        return TRUE;
    }
    g_lnv_dcomp_api_.mod = mod;
    memcpy(&g_lnv_dcomp_api_.create_device2, &p2, sizeof(p2));
    memcpy(&g_lnv_dcomp_api_.create_device, &p1, sizeof(p1));
    g_lnv_dcomp_api_.loaded = true;
    return TRUE;
}

static const LnvDCompApi_ *lnv_dcomp_api_(void)
{
    (void)InitOnceExecuteOnce(&g_lnv_dcomp_once_, lnv_dcomp_load_once_, NULL, NULL);
    return g_lnv_dcomp_api_.loaded ? &g_lnv_dcomp_api_ : NULL;
}

bool lnv_dcomp_is_available_(void)
{
    /* Query OS version via ntdll!RtlGetVersion so caps checks never load dcomp.dll (lazy load in attach). */
    typedef LONG(WINAPI *PfnRtlGetVersion_)(OSVERSIONINFOW *info);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    FARPROC proc;
    PfnRtlGetVersion_ rtl_get_version = NULL;
    OSVERSIONINFOW vi;
    if (ntdll == NULL) return false;
    proc = GetProcAddress(ntdll, "RtlGetVersion");
    if (proc == NULL) return false;
    memcpy(&rtl_get_version, &proc, sizeof(proc));
    memset(&vi, 0, sizeof(vi));
    vi.dwOSVersionInfoSize = (DWORD)sizeof(vi);
    if (rtl_get_version(&vi) != 0) return false;
    /* DirectComposition ships on Windows 8 (6.2) and newer; dcomp.dll loads lazily on first attach. */
    return vi.dwMajorVersion > 6u || (vi.dwMajorVersion == 6u && vi.dwMinorVersion >= 2u);
}

/* Explicit GUID constant avoids clang-cl __uuidof quirks on SDK interfaces. */
static const GUID k_lnv_iid_idcomp_device = {
    0xC37EA93Au, 0xE7AAu, 0x450Du, {0xB1u, 0x6Fu, 0x97u, 0x46u, 0xCBu, 0x04u, 0x07u, 0xF3u}
};

struct LnvDCompState_ {
    const LnvAllocator *allocator;
    HWND hwnd;
    IDCompositionDevice *device;
    IDCompositionTarget *target;
    IDCompositionVisual *visual;
    IDCompositionEffectGroup *effect_group;
    float opacity;
    uint32_t alpha_mode;
    bool prop_bound;
};

static HRESULT lnv_dcomp_apply_opacity_(LnvDCompState_ *s, float opacity)
{
    HRESULT hr;
    if (!isfinite(opacity) || opacity < 0.0f || opacity > 1.0f) {
        return E_INVALIDARG;
    }
    if (s->effect_group == NULL) {
        hr = s->device->CreateEffectGroup(&s->effect_group);
        if (FAILED(hr) || s->effect_group == NULL) {
            return FAILED(hr) ? hr : E_FAIL;
        }
        hr = s->visual->SetEffect(s->effect_group);
        if (FAILED(hr)) {
            s->effect_group->Release();
            s->effect_group = NULL;
            return hr;
        }
    }
    hr = s->effect_group->SetOpacity(opacity);
    if (FAILED(hr)) return hr;
    hr = s->device->Commit();
    if (SUCCEEDED(hr)) {
        s->opacity = opacity;
    }
    return hr;
}

static int32_t lnv_dcomp_on_opacity_cb_(void *gpu_ctx, float opacity)
{
    LnvDCompState_ *s = (LnvDCompState_ *)gpu_ctx;
    HRESULT hr;
    if (s == NULL || s->device == NULL || s->visual == NULL) {
        return (int32_t)E_UNEXPECTED;
    }
    hr = lnv_dcomp_apply_opacity_(s, opacity);
    return SUCCEEDED(hr) ? 0 : (int32_t)hr;
}

LnvResult lnv_dcomp_attach_(const LnvAllocator *allocator,
                            LnvContext *ctx,
                            HWND hwnd,
                            void *rendering_device,
                            void *swapchain,
                            LnvDCompState_ **out_state)
{
    const LnvDCompApi_ *api;
    LONG_PTR ex;
    LnvDCompState_ *s;
    LnvWin32OverlayState_ *ov;
    DXGI_SWAP_CHAIN_DESC1 sc_desc;
    float initial_opacity = 1.0f;
    HRESULT hr;

    if (out_state != NULL) *out_state = NULL;
    if (allocator == NULL || ctx == NULL || out_state == NULL || swapchain == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (hwnd == NULL || !IsWindow(hwnd)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "DirectComposition: invalid HWND for transparent swapchain");
    }
    ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_NOREDIRECTIONBITMAP) == 0) {
        return lnv_context_fail(ctx, LNV_ERR_PRECONDITION,
                                "DirectComposition: transparent swapchain requires HWND created with WS_EX_NOREDIRECTIONBITMAP (LNV_PLATFORM_WINDOW_TRANSPARENT)");
    }
    ov = lnv_win32_overlay_get_own_prop_(hwnd);
    if (ov != NULL) {
        bool busy = false;
        AcquireSRWLockExclusive(&ov->lock);
        busy = (ov->on_opacity != NULL);
        ReleaseSRWLockExclusive(&ov->lock);
        if (busy) {
            return lnv_context_fail(ctx, LNV_ERR_BUSY,
                                    "DirectComposition: HWND already has an active transparent swapchain");
        }
    }
    api = lnv_dcomp_api_();
    if (api == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "DirectComposition: dcomp.dll is unavailable on this system");
    }

    s = (LnvDCompState_ *)lnv_alloc(allocator, sizeof(LnvDCompState_), LNV_ALIGNOF(LnvDCompState_));
    if (s == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "DirectComposition: out of memory");
    }
    memset(s, 0, sizeof(*s));
    s->allocator = allocator;
    s->hwnd = hwnd;
    s->opacity = 1.0f;

    memset(&sc_desc, 0, sizeof(sc_desc));
    hr = ((IDXGISwapChain1 *)swapchain)->GetDesc1(&sc_desc);
    if (FAILED(hr)) {
        lnv_free(allocator, s, sizeof(LnvDCompState_), LNV_ALIGNOF(LnvDCompState_));
        return lnv_context_fail(ctx, LNV_ERR_IO,
                                "DirectComposition: IDXGISwapChain1::GetDesc1 failed (0x%08lx)",
                                (unsigned long)hr);
    }
    s->alpha_mode = (uint32_t)sc_desc.AlphaMode;

    if (api->create_device2 != NULL) {
        hr = api->create_device2((IUnknown *)rendering_device, k_lnv_iid_idcomp_device, (void **)&s->device);
    } else if (rendering_device != NULL && api->create_device != NULL) {
        hr = api->create_device((IDXGIDevice *)rendering_device, k_lnv_iid_idcomp_device, (void **)&s->device);
    } else {
        lnv_free(allocator, s, sizeof(LnvDCompState_), LNV_ALIGNOF(LnvDCompState_));
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "DirectComposition: DCompositionCreateDevice2 is unavailable for this backend");
    }
    if (FAILED(hr) || s->device == NULL) {
        lnv_free(allocator, s, sizeof(LnvDCompState_), LNV_ALIGNOF(LnvDCompState_));
        return lnv_context_fail(ctx, LNV_ERR_IO,
                                "DirectComposition: DCompositionCreateDevice2 failed (0x%08lx)",
                                (unsigned long)(FAILED(hr) ? hr : E_FAIL));
    }
    hr = s->device->CreateTargetForHwnd(hwnd, TRUE, &s->target);
    if (FAILED(hr) || s->target == NULL) {
        lnv_dcomp_destroy_(s);
        return lnv_context_fail(ctx, LNV_ERR_IO,
                                "DirectComposition: CreateTargetForHwnd failed (0x%08lx)",
                                (unsigned long)(FAILED(hr) ? hr : E_FAIL));
    }
    hr = s->device->CreateVisual(&s->visual);
    if (FAILED(hr) || s->visual == NULL) {
        lnv_dcomp_destroy_(s);
        return lnv_context_fail(ctx, LNV_ERR_IO,
                                "DirectComposition: CreateVisual failed (0x%08lx)",
                                (unsigned long)(FAILED(hr) ? hr : E_FAIL));
    }
    hr = s->visual->SetContent((IUnknown *)swapchain);
    if (FAILED(hr)) {
        lnv_dcomp_destroy_(s);
        return lnv_context_fail(ctx, LNV_ERR_IO,
                                "DirectComposition: SetContent failed (0x%08lx)",
                                (unsigned long)hr);
    }
    hr = s->target->SetRoot(s->visual);
    if (FAILED(hr)) {
        lnv_dcomp_destroy_(s);
        return lnv_context_fail(ctx, LNV_ERR_IO,
                                "DirectComposition: SetRoot failed (0x%08lx)",
                                (unsigned long)hr);
    }
    if (ov != NULL) {
        AcquireSRWLockExclusive(&ov->lock);
        if (ov->on_opacity != NULL) {
            ReleaseSRWLockExclusive(&ov->lock);
            lnv_dcomp_destroy_(s);
            return lnv_context_fail(ctx, LNV_ERR_BUSY,
                                    "DirectComposition: HWND already has an active transparent swapchain");
        }
        if (isfinite(ov->opacity) && ov->opacity >= 0.0f && ov->opacity <= 1.0f) {
            initial_opacity = ov->opacity;
        }
        if (initial_opacity < 1.0f) {
            hr = lnv_dcomp_apply_opacity_(s, initial_opacity);
            if (FAILED(hr)) {
                ReleaseSRWLockExclusive(&ov->lock);
                lnv_dcomp_destroy_(s);
                return lnv_context_fail(ctx, LNV_ERR_IO,
                                        "DirectComposition: initial opacity %.3f failed (0x%08lx)",
                                        (double)initial_opacity, (unsigned long)hr);
            }
        } else {
            hr = s->device->Commit();
            if (FAILED(hr)) {
                ReleaseSRWLockExclusive(&ov->lock);
                lnv_dcomp_destroy_(s);
                return lnv_context_fail(ctx, LNV_ERR_IO,
                                        "DirectComposition: Commit failed (0x%08lx)",
                                        (unsigned long)hr);
            }
        }
        ov->applied_opacity = s->opacity;
        ov->applied_alpha_mode = s->alpha_mode;
        ov->on_opacity = lnv_dcomp_on_opacity_cb_;
        ov->gpu_ctx = s;
        s->prop_bound = true;
        ReleaseSRWLockExclusive(&ov->lock);
    } else {
        hr = s->device->Commit();
        if (FAILED(hr)) {
            lnv_dcomp_destroy_(s);
            return lnv_context_fail(ctx, LNV_ERR_IO,
                                    "DirectComposition: Commit failed (0x%08lx)",
                                    (unsigned long)hr);
        }
    }
    *out_state = s;
    return LNV_OK;
}

void lnv_dcomp_destroy_(LnvDCompState_ *state)
{
    const LnvAllocator *a;
    if (state == NULL) return;
    if (state->prop_bound) {
        LnvWin32OverlayState_ *ov = lnv_win32_overlay_get_own_prop_(state->hwnd);
        if (ov != NULL) {
            AcquireSRWLockExclusive(&ov->lock);
            if (ov->on_opacity == lnv_dcomp_on_opacity_cb_ && ov->gpu_ctx == state) {
                ov->on_opacity = NULL;
                ov->gpu_ctx = NULL;
            }
            ReleaseSRWLockExclusive(&ov->lock);
        }
        state->prop_bound = false;
    }
    if (state->visual != NULL) {
        (void)state->visual->SetEffect(NULL);
        (void)state->visual->SetContent(NULL);
    }
    if (state->target != NULL) {
        (void)state->target->SetRoot(NULL);
    }
    if (state->device != NULL) {
        (void)state->device->Commit();
    }
    if (state->effect_group != NULL) {
        state->effect_group->Release();
        state->effect_group = NULL;
    }
    if (state->visual != NULL) {
        state->visual->Release();
        state->visual = NULL;
    }
    if (state->target != NULL) {
        state->target->Release();
        state->target = NULL;
    }
    if (state->device != NULL) {
        state->device->Release();
        state->device = NULL;
    }
    a = state->allocator;
    lnv_free(a, state, sizeof(LnvDCompState_), LNV_ALIGNOF(LnvDCompState_));
}

float lnv_dcomp_opacity_for_test_(const LnvDCompState_ *state)
{
    return state != NULL ? state->opacity : 1.0f;
}

uint32_t lnv_dcomp_alpha_mode_for_test_(const LnvDCompState_ *state)
{
    return state != NULL ? state->alpha_mode : 0u;
}

#endif /* _WIN32 */
