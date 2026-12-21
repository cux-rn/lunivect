/*
 * Lunivect GPU - Windows DirectComposition helper C boundary (RFC-0030 §2 / §7).
 * SPDX-License-Identifier: MIT
 *
 * `<dcomp.h>` is C++-only, so DirectComposition objects live in dcomp_win32.cpp and expose this
 * minimal C interface to D3D11 and D3D12 backends. Loaded dynamically from dcomp.dll with zero
 * static import dependency.
 */
#ifndef LUNIVECT_SRC_GPU_DCOMP_WIN32_H
#define LUNIVECT_SRC_GPU_DCOMP_WIN32_H

#if defined(_WIN32)

#include "lunivect/core.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LnvDCompState_ LnvDCompState_;

/* Shared HWND property bridge (must stay layout-identical to src/platform/backend_sdl3.c). */
#define LNV_WIN32_OVERLAY_PROP_NAME_ L"LnvWin32Overlay"
#define LNV_WIN32_OVERLAY_MAGIC_     0x4C4E564Fu
#define LNV_WIN32_OVERLAY_VERSION_   1u

typedef int32_t (*LnvWin32OverlayOpacityFn_)(void *gpu_ctx, float opacity);

typedef struct LnvWin32OverlayState_ {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    float opacity;
    LnvWin32OverlayOpacityFn_ on_opacity;
    void *gpu_ctx;
} LnvWin32OverlayState_;

/* True when dcomp.dll can be loaded from System32 and exports DCompositionCreateDevice2/Device. */
bool lnv_dcomp_is_available_(void);

/* Attach a DirectComposition target and root visual hosting `swapchain` to `hwnd`.
 * `rendering_device` is IDXGIDevice* (as IUnknown*) for D3D11, or NULL for D3D12.
 * Fails with LNV_ERR_PRECONDITION if `hwnd` lacks WS_EX_NOREDIRECTIONBITMAP, or LNV_ERR_BUSY if
 * another transparent swapchain is already bound to `hwnd`. */
LnvResult lnv_dcomp_attach_(const LnvAllocator *allocator,
                            LnvContext *ctx,
                            HWND hwnd,
                            void *rendering_device,
                            void *swapchain,
                            LnvDCompState_ **out_state);

/* Disconnect visual/target, clear HWND property hook (if still matching), commit, and free. */
void lnv_dcomp_destroy_(LnvDCompState_ *state);

/* Query current opacity applied to the DirectComposition root visual (for tests). */
float lnv_dcomp_opacity_for_test_(const LnvDCompState_ *state);

#ifdef __cplusplus
}
#endif

#endif /* _WIN32 */

#endif /* LUNIVECT_SRC_GPU_DCOMP_WIN32_H */
