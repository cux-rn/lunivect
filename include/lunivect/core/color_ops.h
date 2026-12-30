/*
 * Lunivect Core - perceptual color spaces and tonal palette ops (RFC-0029 Rev 2 §2.2).
 * SPDX-License-Identifier: MIT
 *
 * Implements Oklab/OKLCH (Bjorn Ottosson revised sRGB matrices), perceptual mixing,
 * WCAG 2.x relative-luminance contrast, and an independent CAM16/CIE L* 13-tone palette.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_COLOR_OPS_H
#define LUNIVECT_CORE_COLOR_OPS_H

#include "lunivect/core/math.h"

LNV_EXTERN_C_BEGIN

/** Perceptually uniform Oklab color (linear alpha). @stability experimental */
typedef struct LnvOklab {
    float L;      /* perceived lightness [0, 1] for sRGB gamut */
    float a;      /* green (-) to magenta (+) */
    float b;      /* blue (-) to yellow (+) */
    float alpha;  /* linear alpha [0, 1] */
} LnvOklab;

/** Polar form of Oklab (hue in degrees [0, 360)). @stability experimental */
typedef struct LnvOklch {
    float L;      /* perceived lightness [0, 1] for sRGB gamut */
    float C;      /* chroma >= 0 */
    float h_deg;  /* hue angle in [0, 360) */
    float alpha;  /* linear alpha [0, 1] */
} LnvOklch;

/** Gradient interpolation color space (used on LnvPaint / Render2D gradient extensions). */
typedef uint32_t LnvGradientSpace;
#define LNV_GRADIENT_SPACE_SRGB   0u /* default: preserves existing Render2D behavior */
#define LNV_GRADIENT_SPACE_LINEAR 1u /* linear-light sRGB */
#define LNV_GRADIENT_SPACE_OKLAB  2u /* perceptually uniform Cartesian */
#define LNV_GRADIENT_SPACE_OKLCH  3u /* perceptually uniform polar (shorter-hue arc) */

/** Material 3-style 13-tone palette: 0,10,20,30,40,50,60,70,80,90,95,99,100. @stability experimental */
typedef struct LnvTonalPalette {
    uint32_t size;       /* = sizeof(LnvTonalPalette) */
    LnvColor8 tones[13];
} LnvTonalPalette;

/**
 * Return default-initialized LnvTonalPalette (`size` set, tones zeroed).
 * @thread any-thread
 * @ownership Pure value.
 * @return Default struct.
 * @stability experimental
 */
LNV_INLINE LnvTonalPalette lnv_tonal_palette_default(void)
{
    LnvTonalPalette p;
    size_t i;
    p.size = (uint32_t)sizeof(LnvTonalPalette);
    for (i = 0u; i < 13u; ++i) {
        p.tones[i] = lnv_color8(0u, 0u, 0u, 0u);
    }
    return p;
}

/**
 * Convert sRGB8 (alpha linear) to Oklab.
 * @thread any-thread
 * @ownership Pure value.
 * @return Oklab value (finite).
 * @stability experimental
 */
LNV_API LnvOklab lnv_color_to_oklab(LnvColor8 c);

/**
 * Convert linear RGBA float (may exceed [0,1] for HDR) to Oklab; non-finite channels treated as 0.
 * @thread any-thread
 * @ownership Pure value.
 * @return Oklab value (finite).
 * @stability experimental
 */
LNV_API LnvOklab lnv_linear_to_oklab(LnvColor c);

/**
 * Convert Oklab to clamped sRGB8 (gamut-clipped).
 * @thread any-thread
 * @ownership Pure value.
 * @return Clamped LnvColor8.
 * @stability experimental
 */
LNV_API LnvColor8 lnv_oklab_to_color(LnvOklab lab);

/**
 * Convert Oklab to linear RGBA float (unclamped RGB for HDR/gamut checks; alpha clamped [0,1]).
 * @thread any-thread
 * @ownership Pure value.
 * @return Linear RGBA.
 * @stability experimental
 */
LNV_API LnvColor lnv_oklab_to_linear(LnvOklab lab);

/**
 * Convert sRGB8 to OKLCH (achromatic hues canonicalized to 0.0f).
 * @thread any-thread
 * @ownership Pure value.
 * @return OKLCH value (finite).
 * @stability experimental
 */
LNV_API LnvOklch lnv_color_to_oklch(LnvColor8 c);

/**
 * Convert OKLCH to clamped sRGB8.
 * @thread any-thread
 * @ownership Pure value.
 * @return Clamped LnvColor8.
 * @stability experimental
 */
LNV_API LnvColor8 lnv_oklch_to_color(LnvOklch lch);

/**
 * Convert OKLCH to linear RGBA float without clamping: colours that sRGB does not have get components outside of 0..1
 * (RFC-0055). The alpha is clamped to 0..1, a negative chroma counts as 0.
 * @thread any-thread
 * @ownership Pure value.
 * @return Linear RGBA.
 * @stability experimental
 */
LNV_API LnvColor lnv_oklch_to_linear(LnvOklch lch);

/**
 * A colour of the Display P3 space as linear RGBA float (RFC-0055). `r`, `g`, `b` are what design tools and CSS
 * `color(display-p3 r g b)` show: 0..1 with the curve of sRGB. Colours that sRGB does not have get components outside of
 * 0..1. The alpha is clamped to 0..1; what is not finite counts as 0.
 * @thread any-thread
 * @ownership Pure value.
 * @return Linear RGBA.
 * @stability experimental
 */
LNV_API LnvColor lnv_color_p3(float r, float g, float b, float a);

/**
 * `c` with `times` as much light (RFC-0055): 1 = as it is, 2 = twice the light, one photographic stop. More light than white
 * shows on HDR windows, elsewhere as the nearest colour. The alpha stays.
 * @param times Less than 0 and NaN count as 0.
 * @thread any-thread
 * @ownership Pure value.
 * @return Linear RGBA.
 * @stability experimental
 */
LNV_INLINE LnvColor lnv_color_light(LnvColor c, float times)
{
    float k = times > 0.0f ? times : 0.0f;
    c.r *= k;
    c.g *= k;
    c.b *= k;
    return c;
}

/**
 * The nearest colour that sRGB has (RFC-0055). What fits is only rounded, as lnv_color_to_srgb8 does. A more saturated colour
 * keeps its lightness and hue in OKLCH and loses chroma, the way CSS Color 4 maps gamuts; a brighter one is scaled down to
 * white first. Takes about a microsecond, so keep the result instead of calling this for every pixel.
 * @thread any-thread
 * @ownership Pure value.
 * @return sRGB colour; components that are not finite count as 0.
 * @stability experimental
 */
LNV_API LnvColor8 lnv_color_fit_srgb8(LnvColor c);

/**
 * Perceptual mix in Oklab (premultiplied by alpha); t clamped to [0, 1], NaN -> 0.
 * @thread any-thread
 * @ownership Pure value.
 * @return Mixed sRGB8.
 * @stability experimental
 */
LNV_API LnvColor8 lnv_color_mix_oklab(LnvColor8 a, LnvColor8 b, float t);

/**
 * Perceptual mix in OKLCH; t clamped to [0, 1], NaN -> 0; shorter_hue picks <= 180 deg arc.
 * When `shorter_hue` is false and both hues are identical, no full-circle wrap occurs (stays at that hue).
 * @thread any-thread
 * @ownership Pure value.
 * @return Mixed sRGB8.
 * @stability experimental
 */
LNV_API LnvColor8 lnv_color_mix_oklch(LnvColor8 a, LnvColor8 b, float t, bool shorter_hue);

/**
 * Adjust OKLCH lightness by delta_l (NaN -> 0); returns clamped sRGB8.
 * @thread any-thread
 * @ownership Pure value.
 * @return Adjusted sRGB8.
 * @stability experimental
 */
LNV_API LnvColor8 lnv_color_adjust_lightness(LnvColor8 c, float delta_l);

/**
 * WCAG 2.x relative luminance contrast ratio in [1.0f, 21.0f]
 * (ignores alpha; treats inputs as opaque sRGB).
 * @thread any-thread
 * @ownership Pure value.
 * @return Ratio in [1, 21].
 * @stability experimental
 */
LNV_API float lnv_color_contrast_ratio(LnvColor8 fg, LnvColor8 bg);

/**
 * Generate a 13-tone HCT-style tonal palette from `seed` (independent C17 implementation from
 * published CAM16 / L* equations; does not copy Material Color Utilities code).
 * @thread any-thread
 * @ownership Writes caller-owned `*out_palette` (guarded by `out_palette->size >= sizeof(LnvTonalPalette)`).
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT (NULL or size too small).
 * @stability experimental
 */
LNV_API LnvResult lnv_color_hct_palette_from_seed(LnvColor8 seed, LnvTonalPalette *out_palette);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_COLOR_OPS_H */
