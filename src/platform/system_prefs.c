/*
 * Lunivect Platform - shared system appearance/accessibility preference helpers (RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

#include <math.h>
#include <string.h>

static uint8_t lnv_sys_prefs_clamp_u8_(double v)
{
    double s;
    if (!isfinite(v) || v <= 0.0) return 0u;
    if (v >= 1.0) return 255u;
    s = floor(v * 255.0 + 0.5);
    if (s <= 0.0) return 0u;
    if (s >= 255.0) return 255u;
    return (uint8_t)s;
}

void lnv_system_prefs_color_from_abgr_(uint32_t abgr, LnvColor8 *out_color)
{
    if (out_color == NULL) return;
    /* Win32 HKCU\Software\Microsoft\Windows\DWM\AccentColor stores 0xAABBGGRR. */
    out_color->r = (uint8_t)(abgr & 0xFFu);
    out_color->g = (uint8_t)((abgr >> 8u) & 0xFFu);
    out_color->b = (uint8_t)((abgr >> 16u) & 0xFFu);
    out_color->a = 255u;
}

void lnv_system_prefs_color_from_argb_(uint32_t argb, LnvColor8 *out_color)
{
    if (out_color == NULL) return;
    /* Win32 DwmGetColorizationColor returns 0xAARRGGBB. */
    out_color->r = (uint8_t)((argb >> 16u) & 0xFFu);
    out_color->g = (uint8_t)((argb >> 8u) & 0xFFu);
    out_color->b = (uint8_t)(argb & 0xFFu);
    out_color->a = 255u;
}

bool lnv_system_prefs_color_from_srgb_f64_(double r, double g, double b, LnvColor8 *out_color)
{
    if (out_color == NULL) return false;
    if (!isfinite(r) || !isfinite(g) || !isfinite(b)) return false;
    /* XDG Portal spec uses out-of-range values (< 0 or > 1) to signal "unset". */
    if (r < 0.0 || r > 1.0 || g < 0.0 || g > 1.0 || b < 0.0 || b > 1.0) return false;
    out_color->r = lnv_sys_prefs_clamp_u8_(r);
    out_color->g = lnv_sys_prefs_clamp_u8_(g);
    out_color->b = lnv_sys_prefs_clamp_u8_(b);
    out_color->a = 255u;
    return true;
}

bool lnv_system_prefs_equal_(const LnvSystemPrefs *a, const LnvSystemPrefs *b)
{
    if (a == NULL || b == NULL) return false;
    if (a->theme != b->theme) return false;
    if (a->known_mask != b->known_mask) return false;
    if ((a->known_mask & LNV_SYS_PREF_HIGH_CONTRAST_KNOWN) != 0u && a->high_contrast != b->high_contrast) {
        return false;
    }
    if ((a->known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) != 0u && a->reduced_motion != b->reduced_motion) {
        return false;
    }
    if ((a->known_mask & LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN) != 0u &&
        a->reduced_transparency != b->reduced_transparency) {
        return false;
    }
    if ((a->known_mask & LNV_SYS_PREF_FONT_SCALE_KNOWN) != 0u && a->font_scale != b->font_scale) return false;
    if ((a->known_mask & LNV_SYS_PREF_ACCENT_COLOR_KNOWN) != 0u) {
        if (a->accent_color.r != b->accent_color.r ||
            a->accent_color.g != b->accent_color.g ||
            a->accent_color.b != b->accent_color.b ||
            a->accent_color.a != b->accent_color.a) {
            return false;
        }
    }
    return true;
}

void lnv_system_prefs_emit_if_changed_(LnvPlatform *p, LnvSystemPrefs *last_prefs,
                                       bool *has_last, const LnvSystemPrefs *cur)
{
    LnvEvent ev;
    if (p == NULL || last_prefs == NULL || has_last == NULL || cur == NULL) return;
    if (!(*has_last)) {
        *last_prefs = *cur;
        *has_last = true;
        return;
    }
    if (lnv_system_prefs_equal_(last_prefs, cur)) return;
    *last_prefs = *cur;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_SYSTEM_PREFS_CHANGED;
    ev.window_id = 0u;
    ev.timestamp_ns = lnv_time_now_ns();
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}
