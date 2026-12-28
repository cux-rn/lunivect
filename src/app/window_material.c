/*
 * Lunivect App - the material of a window and the theme (RFC-0054 section 4).
 * SPDX-License-Identifier: MIT
 */
#include "window_material.h"

bool lnv_app_material_can_(const LnvPlatform *platform, const LnvGpuDevice *device, LnvWindowMaterial material)
{
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvGpuCaps gc = lnv_gpu_caps_init();
    if (material == LNV_WINDOW_MATERIAL_NONE) return false;
    if (lnv_platform_caps_ex(platform, &cx) != LNV_OK || !cx.window_transparent || (cx.window_materials & (1u << material)) == 0u) {
        return false;
    }
    return lnv_gpu_device_caps(device, &gc) == LNV_OK && (gc.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) != 0u;
}

void lnv_app_material_sync_(LnvAppMaterial_ *m, LnvPlatform *platform, LnvPlatformWindow *window, LnvUi *ui, const LnvTheme *theme,
                            bool dark)
{
    LnvWindowMaterial to = m->want;
    LnvValue v;
    if (!m->can) return;
    if (theme != NULL && lnv_theme_token(theme, "window.background", &v) == LNV_OK &&
        (v.type == LNV_VALUE_COLOR || v.type == LNV_VALUE_COLOR_WIDE)) {
        const LnvColor8 c = v.type == LNV_VALUE_COLOR ? v.u.color : v.u.wide.nearest;
        dark = 299u * c.r + 587u * c.g + 114u * c.b < 128000u;
    }
    if (ui != NULL && theme != NULL && lnv_theme_token(theme, "theme.highContrast", &v) == LNV_OK && v.type == LNV_VALUE_BOOL && v.u.b) {
        to = LNV_WINDOW_MATERIAL_NONE;
    }
    if (to != m->now || (to != LNV_WINDOW_MATERIAL_NONE && dark != m->dark)) {
        LnvResult r = lnv_platform_window_set_material(platform, window, to, dark);   /* an error is in the log */
        if (r != LNV_OK) {
            /* An opaque ground is right whatever is under it. */
            to = m->want = LNV_WINDOW_MATERIAL_NONE;
            if (m->now != LNV_WINDOW_MATERIAL_NONE) (void)lnv_platform_window_set_material(platform, window, to, dark);
        }
        m->now = to;
        m->dark = dark;
    }
    if (ui != NULL && lnv_ui_window_ground(ui) != (m->now != LNV_WINDOW_MATERIAL_NONE)) {
        (void)lnv_ui_set_window_ground(ui, m->now != LNV_WINDOW_MATERIAL_NONE);
    }
}
