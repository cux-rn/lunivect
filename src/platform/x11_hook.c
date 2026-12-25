/*
 * Lunivect Platform - shares out the X11 event hook of SDL (RFC-0042 section 3.4).
 * SPDX-License-Identifier: MIT
 */
#include "x11_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <SDL3/SDL.h>

/* There is one SDL in a process, and one platform on it at a time. */
static struct { LnvX11HookFn_ fn; void *user; } lnv_x11_hooks_[LNV_X11_HOOK_COUNT_];

static bool SDLCALL lnv_x11_hook_(void *userdata, XEvent *xevent)
{
    uint32_t i;
    LNV_UNUSED(userdata);
    for (i = 0u; i < LNV_X11_HOOK_COUNT_; ++i) {
        if (lnv_x11_hooks_[i].fn != NULL && !lnv_x11_hooks_[i].fn(lnv_x11_hooks_[i].user, (const void *)xevent)) return false;
    }
    return true;
}

void lnv_x11_hook_set_(uint32_t who, LnvX11HookFn_ fn, void *user)
{
    uint32_t i;
    bool any = false;
    lnv_x11_hooks_[who].fn = fn;
    lnv_x11_hooks_[who].user = user;
    for (i = 0u; i < LNV_X11_HOOK_COUNT_; ++i) any = any || lnv_x11_hooks_[i].fn != NULL;
    SDL_SetX11EventHook(any ? lnv_x11_hook_ : NULL, NULL);
}

#endif
