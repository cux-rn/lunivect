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

/* True when OS version supports DirectComposition (does NOT load dcomp.dll). */
bool lnv_dcomp_is_available_(void);

/* Attach a DirectComposition target and root visual hosting `swapchain` to `hwnd`.
 * Lazily loads dcomp.dll on first call.
 * `rendering_device` is IDXGIDevice* (as IUnknown*) for D3D11, or NULL for D3D12.
 * Fails with LNV_ERR_PRECONDITION if `hwnd` lacks WS_EX_NOREDIRECTIONBITMAP, or LNV_ERR_BUSY if
 * another transparent swapchain is already bound to `hwnd`. */
LnvResult lnv_dcomp_attach_(const LnvAllocator *allocator,
                            LnvContext *ctx,
                            HWND hwnd,
                            void *rendering_device,
                            void *swapchain,
                            LnvDCompState_ **out_state);

/* Disconnect visual/target, clear HWND property hook under SRWLOCK, commit, and free. */
void lnv_dcomp_destroy_(LnvDCompState_ *state);

/* Query current opacity applied to the DirectComposition root visual (for tests). */
float lnv_dcomp_opacity_for_test_(const LnvDCompState_ *state);

/* Query DXGI_ALPHA_MODE read back via IDXGISwapChain1::GetDesc1 (for tests). */
uint32_t lnv_dcomp_alpha_mode_for_test_(const LnvDCompState_ *state);

#ifdef __cplusplus
}
#endif

#endif /* _WIN32 */

#endif /* LUNIVECT_SRC_GPU_DCOMP_WIN32_H */
