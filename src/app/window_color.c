/*
 * Lunivect App - windows with more colours and more light than sRGB (RFC-0055 section 5).
 * SPDX-License-Identifier: MIT
 *
 * Such a window draws into a floating-point texture with the curve of sRGB, so that everything blends as in an ordinary window, and a
 * last pass turns that into what the screen wants. On an ordinary display it is an ordinary window: no texture, no pass.
 */
#include "window_color.h"

#include "lunivect/render2d.h"

#include <string.h>

#define LNV_WINDOW_COLOR_AUTO_ 0u
#define LNV_WINDOW_COLOR_WIDE_ 1u
#define LNV_WINDOW_COLOR_HDR_  2u

/* `auto` keeps the light this long after the last thing that needed it: a cut in a film must not make the screen pump. */
#define LNV_WINDOW_COLOR_KEEP_NS_ (2 * LNV_NS_PER_SEC)

static LnvResult lnv_wcolor_attach_(const LnvAllocator *allocator, const LnvWindowColor *want, LnvAppColor_ **out)
{
    LnvAppColor_ *c = (LnvAppColor_ *)lnv_alloc(allocator, sizeof(LnvAppColor_), LNV_ALIGNOF(LnvAppColor_));
    if (c == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(c, 0, sizeof(*c));
    c->ops = want->ops;
    c->want = want;
    c->display = lnv_window_display_color_init();
    c->active = LNV_DISPLAY_COLOR_SRGB;
    c->space = LNV_GPU_COLOR_SPACE_SRGB;
    c->stale = true;
    *out = c;
    return LNV_OK;
}

static void lnv_wcolor_drop_texture_(LnvAppColor_ *c, LnvGpuDevice *device)
{
    if (c->texture.id == 0u) return;
    lnv_gpu_texture_destroy(device, c->texture);
    c->texture.id = 0u;
}

static void lnv_wcolor_detach_(LnvAppColor_ *c, const LnvAllocator *allocator, LnvGpuDevice *device)
{
    lnv_wcolor_drop_texture_(c, device);
    lnv_free(allocator, c, sizeof(LnvAppColor_), LNV_ALIGNOF(LnvAppColor_));
}

/* What the window would like to be on its display: the table of RFC-0055 section 3.3. */
static LnvDisplayColor lnv_wcolor_goal_(const LnvAppColor_ *c)
{
    if (c->want == NULL || c->broken || c->display.kind < LNV_DISPLAY_COLOR_WIDE) return LNV_DISPLAY_COLOR_SRGB;
    if (c->display.kind == LNV_DISPLAY_COLOR_WIDE || c->want->kind == LNV_WINDOW_COLOR_WIDE_) return LNV_DISPLAY_COLOR_WIDE;
    return c->want->kind == LNV_WINDOW_COLOR_HDR_ || c->lit ? LNV_DISPLAY_COLOR_HDR : LNV_DISPLAY_COLOR_WIDE;
}

static LnvGpuColorSpace lnv_wcolor_space_(const LnvAppColor_ *c, LnvDisplayColor goal)
{
    const bool p3 = (c->spaces & (1u << LNV_GPU_COLOR_SPACE_DISPLAY_P3)) != 0u;
    const bool linear = (c->spaces & (1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR)) != 0u;
    if (goal == LNV_DISPLAY_COLOR_SRGB) return LNV_GPU_COLOR_SPACE_SRGB;
    if (goal == LNV_DISPLAY_COLOR_HDR && linear) return LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    if (p3) return LNV_GPU_COLOR_SPACE_DISPLAY_P3;   /* half the memory of the other */
    return linear ? LNV_GPU_COLOR_SPACE_SCRGB_LINEAR : LNV_GPU_COLOR_SPACE_SRGB;
}

/* `active` from what the swapchain really has, and the light that goes with it. */
static void lnv_wcolor_settle_(LnvAppColor_ *c, const LnvAppColorWindow_ *w)
{
    const LnvDisplayColor goal = lnv_wcolor_goal_(c);
    bool need;
    if (c->space == LNV_GPU_COLOR_SPACE_SRGB) c->active = LNV_DISPLAY_COLOR_SRGB;
    else if (c->space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR && goal == LNV_DISPLAY_COLOR_HDR) c->active = LNV_DISPLAY_COLOR_HDR;
    else c->active = LNV_DISPLAY_COLOR_WIDE;
    need = c->active == LNV_DISPLAY_COLOR_HDR;
    if (need != c->asked) {
        c->asked = need;
        (void)lnv_platform_window_request_headroom(w->platform, w->pw, need);
    }
}

static void lnv_wcolor_plan_(LnvAppColor_ *c, const LnvAppColorWindow_ *w)
{
    LnvWindowDisplayColor d = lnv_window_display_color_init();
    LnvGpuColorSpace space;
    LnvDisplayColor goal;
    if (lnv_platform_window_display_color(w->platform, w->pw, &d) != LNV_OK) d = lnv_window_display_color_init();
    if (d.kind != c->display.kind) c->stale = true;
    c->display = d;
    if (c->stale) c->failed = c->broken = false;
    goal = lnv_wcolor_goal_(c);
    if (c->stale && goal != LNV_DISPLAY_COLOR_SRGB) {
        LnvNativeSurface surface;
        c->spaces = 0u;
        if (lnv_platform_window_native_surface(w->pw, &surface) == LNV_OK) c->spaces = lnv_gpu_surface_color_spaces(w->device, &surface);
        c->stale = false;
    } else if (c->stale) {
        c->stale = false;
        c->spaces = 0u;
    }
    space = c->failed ? c->space : lnv_wcolor_space_(c, goal);
    if (space != c->space || c->renewed) {
        LnvResult r = lnv_gpu_swapchain_set_color_space(w->sc, LNV_GPU_FORMAT_UNDEFINED, space);
        if (r == LNV_OK) {
            c->space = space;
        } else if (r != LNV_ERR_DEVICE_LOST) {
            c->failed = true;
            LNV_LOG_WARNF(w->ctx, "app", "window %u keeps its colors: the swapchain cannot have color space %u (%s)",
                          (unsigned)lnv_platform_window_id(w->pw), (unsigned)space, lnv_result_name(r));
            if (c->renewed && lnv_gpu_swapchain_set_color_space(w->sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SRGB) == LNV_OK) {
                c->space = LNV_GPU_COLOR_SPACE_SRGB;
            }
        }
        if (r != LNV_ERR_DEVICE_LOST) c->renewed = false;
    }
    lnv_wcolor_settle_(c, w);
    if (c->active == LNV_DISPLAY_COLOR_SRGB) lnv_wcolor_drop_texture_(c, w->device);
}

static LnvResult lnv_wcolor_begin_(LnvAppColor_ *c, const LnvAppColorWindow_ *w, LnvGpuTexture screen, LnvGpuTexture *out_target)
{
    LnvGpuTextureDesc td;
    LnvResult r;
    memset(&td, 0, sizeof(td));
    r = lnv_gpu_texture_desc(w->device, screen, &td);   /* not the size of the window: that may have changed since */
    if (r != LNV_OK) return r;
    if (c->texture.id != 0u && (c->width != td.width || c->height != td.height)) lnv_wcolor_drop_texture_(c, w->device);
    if (c->texture.id == 0u) {
        LnvGpuTextureDesc nd = lnv_gpu_texture_desc_default();
        nd.width = td.width;
        nd.height = td.height;
        nd.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
        nd.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        nd.debug_name = "window (wide)";
        r = lnv_gpu_texture_create(w->device, &nd, NULL, &c->texture);
        if (r != LNV_OK) {
            c->texture.id = 0u;
            if (r != LNV_ERR_DEVICE_LOST) c->broken = true;   /* the next frame is an ordinary one */
            return r;
        }
        c->width = td.width;
        c->height = td.height;
    }
    *out_target = c->texture;
    return LNV_OK;
}

static LnvResult lnv_wcolor_end_(LnvAppColor_ *c, const LnvAppColorWindow_ *w, LnvGpuCommandBuffer *cmd, LnvGpuTexture screen)
{
    LnvRender2DOutputDesc od = lnv_render2d_output_desc_default();
    od.source = c->texture;
    od.target = screen;
    od.color_space = c->space;
    od.white = c->display.white;
    od.headroom = lnv_app_color_headroom_(c);
    return lnv_render2d_output(w->render2d, cmd, &od);
}

static bool lnv_wcolor_light_(LnvAppColor_ *c, float light, int64_t now_ns)
{
    if (c->want == NULL || c->want->kind != LNV_WINDOW_COLOR_AUTO_) return false;
    if (light > 1.001f) {
        const bool first = !c->lit;
        c->lit = true;
        c->off_ns = 0;
        return first && c->display.kind == LNV_DISPLAY_COLOR_HDR;
    }
    if (c->lit && c->off_ns == 0) c->off_ns = now_ns + LNV_WINDOW_COLOR_KEEP_NS_;
    return false;
}

static bool lnv_wcolor_tick_(LnvAppColor_ *c, const LnvAppColorWindow_ *w, int64_t now_ns)
{
    if (c->off_ns == 0 || now_ns < c->off_ns) return false;
    c->off_ns = 0;
    c->lit = false;
    /* The swapchain can be changed only with a frame. Without a change nothing on the screen is different: no frame. */
    if (!c->failed && lnv_wcolor_space_(c, lnv_wcolor_goal_(c)) != c->space) return true;
    lnv_wcolor_settle_(c, w);
    return false;
}

static const LnvAppColorOps_ lnv_wcolor_ops_ = {
    lnv_wcolor_attach_, lnv_wcolor_detach_, lnv_wcolor_plan_, lnv_wcolor_begin_, lnv_wcolor_end_, lnv_wcolor_light_, lnv_wcolor_tick_,
};

static const LnvWindowColor lnv_wcolor_auto_ = {LNV_WINDOW_COLOR_AUTO_, &lnv_wcolor_ops_};
static const LnvWindowColor lnv_wcolor_wide_ = {LNV_WINDOW_COLOR_WIDE_, &lnv_wcolor_ops_};
static const LnvWindowColor lnv_wcolor_hdr_ = {LNV_WINDOW_COLOR_HDR_, &lnv_wcolor_ops_};

const LnvWindowColor *lnv_window_color_auto(void) { return &lnv_wcolor_auto_; }
const LnvWindowColor *lnv_window_color_wide(void) { return &lnv_wcolor_wide_; }
const LnvWindowColor *lnv_window_color_hdr(void) { return &lnv_wcolor_hdr_; }
