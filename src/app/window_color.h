/*
 * Lunivect App - internal: windows with more colours and more light than sRGB (RFC-0055 section 5).
 * SPDX-License-Identifier: MIT
 *
 * app.c reaches the code only through LnvWindowColor::ops, which only lnv_window_color_auto(), _wide() and _hdr() point to: a
 * program that calls none of them is linked without it.
 */
#ifndef LUNIVECT_SRC_APP_WINDOW_COLOR_H
#define LUNIVECT_SRC_APP_WINDOW_COLOR_H

#include "lunivect/app.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvAppColor_ LnvAppColor_;

/* What this file needs to know of a window; app.c fills it in for each call. */
typedef struct LnvAppColorWindow_ {
    LnvContext *ctx;
    LnvPlatform *platform;
    LnvPlatformWindow *pw;
    LnvGpuDevice *device;
    LnvGpuSwapchain *sc;            /* NULL while there is none */
    LnvRender2D *render2d;
} LnvAppColorWindow_;

typedef struct LnvAppColorOps_ {
    LnvResult (*attach)(const LnvAllocator *allocator, const LnvWindowColor *want, LnvAppColor_ **out);
    void (*detach)(LnvAppColor_ *c, const LnvAllocator *allocator, LnvGpuDevice *device);
    /* Before a GPU frame: look at the display, and change the swapchain if it has to. `sc` is not NULL. Nothing of this is an error
     * for the window: what cannot be done is logged once. */
    void (*plan)(LnvAppColor_ *c, const LnvAppColorWindow_ *w);
    /* Only while `active` is not SRGB. The texture that the frame is drawn into, as large as `screen` ... */
    LnvResult (*begin)(LnvAppColor_ *c, const LnvAppColorWindow_ *w, LnvGpuTexture screen, LnvGpuTexture *out_target);
    /* ... and what turns it into the values of the swapchain. */
    LnvResult (*end)(LnvAppColor_ *c, const LnvAppColorWindow_ *w, LnvGpuCommandBuffer *cmd, LnvGpuTexture screen);
    /* After a frame whose brightest colour was `light` times white. true: draw it again, there is more light now. */
    bool (*light)(LnvAppColor_ *c, float light, int64_t now_ns);
    /* At `off_ns` or later: give the light back. true: a frame is needed for it. */
    bool (*tick)(LnvAppColor_ *c, const LnvAppColorWindow_ *w, int64_t now_ns);
} LnvAppColorOps_;

struct LnvWindowColor {
    uint32_t kind;                  /* window_color.c */
    const LnvAppColorOps_ *ops;
};

/* The state of a window that has asked for more than sRGB at some time. */
struct LnvAppColor_ {
    const LnvAppColorOps_ *ops;
    const LnvWindowColor *want;     /* NULL: sRGB again */
    LnvWindowDisplayColor display;  /* as of the last plan */
    uint32_t spaces;                /* lnv_gpu_surface_color_spaces, as of the last stale plan */
    LnvDisplayColor active;         /* SRGB, WIDE or HDR */
    LnvGpuColorSpace space;         /* of the swapchain */
    LnvGpuTexture texture;          /* RGBA16_FLOAT; none while `active` is SRGB */
    uint32_t width, height;         /* of the texture */
    int64_t off_ns;                 /* nothing above white has been drawn lately: give the light back then; 0: no such time */
    bool lit;                       /* `auto`: what was drawn last needs light above white, or did until a moment ago */
    bool asked;                     /* the platform was asked for it */
    bool stale;                     /* look again at everything; set by app.c too */
    bool renewed;                   /* the swapchain was made anew with the device: its colour space may be another one */
    bool failed;                    /* the swapchain could not be changed: do not try again before something is different */
    bool broken;                    /* no memory for the texture: sRGB until something is different */
};

/* What the window has of the light of its display in this frame. */
static inline float lnv_app_color_headroom_(const LnvAppColor_ *c)
{
    return c != NULL && c->active == LNV_DISPLAY_COLOR_HDR ? c->display.headroom : 1.0f;
}

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_WINDOW_COLOR_H */
