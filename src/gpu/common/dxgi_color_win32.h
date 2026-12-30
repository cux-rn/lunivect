/*
 * Lunivect GPU - colour spaces of DXGI swapchains (RFC-0055).
 * SPDX-License-Identifier: MIT
 *
 * Included only by the Windows DXGI backends (d3d11.c, d3d12.c). Valid as both C17 and C++17.
 *
 * DXGI has one wide colour space that every flip-model swapchain can have: linear values with the primaries of sRGB in
 * R16G16B16A16_FLOAT, 1.0 = 80 nits on an HDR display and the white of the display elsewhere. The system converts from it to
 * whatever the display is, so it is offered regardless of the display.
 */
#ifndef LUNIVECT_GPU_DXGI_COLOR_WIN32_H
#define LUNIVECT_GPU_DXGI_COLOR_WIN32_H

#if defined(_WIN32)

#include "lunivect/gpu.h"

#include <dxgi1_4.h>

#ifdef __cplusplus
#  define LNV_DXGI_COLOR_CALL_(o, m, ...) ((o)->m(__VA_ARGS__))
#  define LNV_DXGI_COLOR_IID_(name) (name)
#else
#  define LNV_DXGI_COLOR_CALL_(o, m, ...) ((o)->lpVtbl->m((o), __VA_ARGS__))
#  define LNV_DXGI_COLOR_IID_(name) (&(name))
#endif

/* Tell the system what the values in the buffers mean, after they got the format `storage`. */
static HRESULT lnv_dxgi_apply_color_space_(IDXGISwapChain3 *swapchain, DXGI_FORMAT storage)
{
    const DXGI_COLOR_SPACE_TYPE want = storage == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    UINT support = 0u;
    HRESULT hr = LNV_DXGI_COLOR_CALL_(swapchain, CheckColorSpaceSupport, want, &support);
    if (SUCCEEDED(hr) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0u) hr = DXGI_ERROR_UNSUPPORTED;
    if (SUCCEEDED(hr)) hr = LNV_DXGI_COLOR_CALL_(swapchain, SetColorSpace1, want);
    return hr;
}

/* Windows 10 or later: IDXGISwapChain3 comes with IDXGIFactory4. */
static bool lnv_dxgi_has_color_spaces_(IDXGIFactory2 *factory)
{
    IDXGIFactory4 *f4 = NULL;
    if (factory == NULL) return false;
    if (FAILED(LNV_DXGI_COLOR_CALL_(factory, QueryInterface, LNV_DXGI_COLOR_IID_(IID_IDXGIFactory4), (void **)&f4)) || f4 == NULL) return false;
#ifdef __cplusplus
    (void)f4->Release();
#else
    (void)f4->lpVtbl->Release(f4);
#endif
    return true;
}

static uint32_t lnv_dxgi_color_spaces_(const LnvGpuCaps *caps, const LnvNativeSurface *surface)
{
    uint32_t bits = 1u << LNV_GPU_COLOR_SPACE_SRGB;
    if (caps->hdr_output && surface->kind == LNV_NATIVE_SURFACE_WIN32) bits |= 1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    return bits;
}

#endif /* _WIN32 */
#endif /* LUNIVECT_GPU_DXGI_COLOR_WIN32_H */
