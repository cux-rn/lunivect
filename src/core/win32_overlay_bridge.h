/*
 * Lunivect Core - internal Win32 overlay opacity bridge shared by Platform and GPU (RFC-0030).
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/platform, src/gpu, and repository tests may include this file.
 *
 * Lives under src/core/ so Platform and GPU share one authoritative layout and SRWLOCK without
 * introducing a Platform <-> GPU dependency edge.
 */
#ifndef LUNIVECT_SRC_CORE_WIN32_OVERLAY_BRIDGE_H
#define LUNIVECT_SRC_CORE_WIN32_OVERLAY_BRIDGE_H

#if defined(_WIN32)

#include "lunivect/core.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LNV_WIN32_OVERLAY_PROP_NAME_ L"LnvWin32Overlay"
#define LNV_WIN32_OVERLAY_MAGIC_     0x4C4E564Fu
#define LNV_WIN32_OVERLAY_VERSION_   1u

typedef int32_t (*LnvWin32OverlayOpacityFn_)(void *gpu_ctx, float opacity);

/* Guarded by `lock` for every cross-thread access between the platform thread (set_opacity,
 * window destroy) and the GPU device owner thread (dcomp attach, dcomp destroy).
 * Note: `lock` does NOT protect the lifetime of this struct itself; callers must still guarantee
 * that any transparent swapchain is destroyed before its native window surface. */
typedef struct LnvWin32OverlayState_ {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    float opacity;                         /* desired [0.0f, 1.0f], default 1.0f */
    float applied_opacity;                 /* last opacity committed to DComp visual */
    uint32_t applied_alpha_mode;           /* DXGI_ALPHA_MODE read back via IDXGISwapChain1::GetDesc1 */
    LnvWin32OverlayOpacityFn_ on_opacity;  /* invoked while holding `lock` exclusively */
    void *gpu_ctx;
    SRWLOCK lock;
} LnvWin32OverlayState_;

LNV_STATIC_ASSERT(sizeof(LnvWin32OverlayState_) >= 40u,
                  "LnvWin32OverlayState_ size sanity check");
LNV_STATIC_ASSERT(offsetof(LnvWin32OverlayState_, magic) == 0u,
                  "LnvWin32OverlayState_::magic must sit at offset 0");
LNV_STATIC_ASSERT(offsetof(LnvWin32OverlayState_, version) == 4u,
                  "LnvWin32OverlayState_::version must sit at offset 4");
LNV_STATIC_ASSERT(offsetof(LnvWin32OverlayState_, struct_size) == 8u,
                  "LnvWin32OverlayState_::struct_size must sit at offset 8");

#ifdef __cplusplus
}
#endif

#endif /* _WIN32 */

#endif /* LUNIVECT_SRC_CORE_WIN32_OVERLAY_BRIDGE_H */

/* Opt-in helper placed outside the main include guard so unity builds that include the struct-only
 * header first can still materialize the lookup helper in a later TU section, while amalgamation
 * units that never call it avoid -Wunused-function. */
#if defined(_WIN32) && defined(LNV_WIN32_OVERLAY_WANT_LOOKUP_) && \
    !defined(LUNIVECT_SRC_CORE_WIN32_OVERLAY_LOOKUP_DEFINED_)
#define LUNIVECT_SRC_CORE_WIN32_OVERLAY_LOOKUP_DEFINED_ 1
#ifdef __cplusplus
extern "C" {
#endif
LNV_INLINE LnvWin32OverlayState_ *lnv_win32_overlay_get_own_prop_(HWND hwnd)
{
    DWORD pid = 0u;
    HANDLE h;
    LnvWin32OverlayState_ *ov;
    if (hwnd == NULL || !IsWindow(hwnd)) return NULL;
    (void)GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return NULL;
    h = GetPropW(hwnd, LNV_WIN32_OVERLAY_PROP_NAME_);
    if (h == NULL) return NULL;
    ov = (LnvWin32OverlayState_ *)h;
    if (ov->magic != LNV_WIN32_OVERLAY_MAGIC_ ||
        ov->version != LNV_WIN32_OVERLAY_VERSION_ ||
        ov->struct_size < (uint32_t)sizeof(LnvWin32OverlayState_)) {
        return NULL;
    }
    return ov;
}
#ifdef __cplusplus
}
#endif
#endif /* _WIN32 && LNV_WIN32_OVERLAY_WANT_LOOKUP_ */
