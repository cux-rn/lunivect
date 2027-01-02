/**
 * Lunivect Render2D - ready-made filters: blurs with a direction, looks of old screens, distortions, corrections of pictures (RFC-0052).
 * SPDX-License-Identifier: MIT
 *
 * Every function fills in one LnvFilterOp for the `filters` of a layer or a backdrop, or for the `filter` and `backdropFilter` of a control:
 *
 *     LnvFilterOp f = lnv_effect_vignette(0.6f, 0.4f, 0.6f, lnv_color8(0, 0, 0, 255));
 *     LnvValue v = lnv_value_filters(&f, 1u);
 *     lnv_ui_set_property(ui, node, LNV_PROP_FILTER, &v);
 *
 * Each is a shader of its own, and a program contains those whose function it calls.
 *
 * Lengths are DIP and angles radians, clockwise from the x axis. Places are in the coordinates of the layer; for a control (0, 0) is the
 * top left of its box. A number that is out of range counts as the nearest one that is allowed, and NaN as 0. The first number, `amount`
 * or the like, can go down to 0, where the picture is unchanged: animate that one. A transition between two filters of the same
 * function interpolates all their numbers.
 *
 * Beside the layer there is nothing, so blurs and distortions of something that fills its box, such as a photo, let what is behind show at the
 * edges. To repeat the edge pixels instead:
 *
 *     f.u.custom.flags |= LNV_FILTER_CUSTOM_CLAMP;
 *
 * @stability experimental
 */
#ifndef LUNIVECT_RENDER2D_EFFECTS_H
#define LUNIVECT_RENDER2D_EFFECTS_H

#include "lunivect/render2d.h"

LNV_EXTERN_C_BEGIN

/* ---- Blurs ---------------------------------------------------------------------------------------- */

/**
 * Blur along a line, as something looks that moves fast in that direction.
 * @param length From one end of the trace to the other, 0..512.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_directional_blur(float angle, float length);

/**
 * Rays from `center` outwards, as if the picture came closer. They end at most 128 DIP beside the layer.
 * @param amount 0..0.95: how far on the way to `center` the other end of the ray is.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_zoom_blur(LnvVec2 center, float amount);

/**
 * Blur along arcs around `center`, as if the picture turned. They end at most 256 DIP beside the layer.
 * @param angle From one end of the arc to the other, 0..2 pi.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_spin_blur(LnvVec2 center, float angle);

/**
 * A blur that grows along a line: sigma `from_sigma` at `from` and before it, `to_sigma` at `to` and behind it. In a `backdropFilter`
 * the glass under a title bar that ends without an edge.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_progressive_blur(LnvVec2 from, LnvVec2 to, float from_sigma, float to_sigma);

/* ---- Distortions ---------------------------------------------------------------------------------- */

/**
 * Every pixel shows what is somewhere else, and `map` says where: its red moves along x and its green along y. 128 of 255 is no movement,
 * 255 is `x` or `y` further, 0 as much back. The map is stretched over the layer.
 * @param map 2D, SAMPLED, filterable and not _SRGB; borrowed as in lnv_canvas_draw_texture. {0}: nothing is moved.
 * @param x -256..256.
 * @param y -256..256.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership Borrows the texture `map` as lnv_canvas_draw_texture does.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_displace(LnvGpuTexture map, float x, float y);

/**
 * Waves that run in the direction `angle` and move the picture to and fro across it.
 * @param amplitude 0..256.
 * @param wavelength From one crest to the next, >= 1.
 * @param phase Grows with time to let the wave run; 2 pi is one wavelength.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_wave(float angle, float amplitude, float wavelength, float phase);

/**
 * Rings on water around `center`, weaker further out and gone at `radius`.
 * @param amplitude 0..256.
 * @param wavelength >= 1.
 * @param phase Grows with time to let the rings run outwards.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_ripple(LnvVec2 center, float amplitude, float wavelength, float phase, float radius);

/**
 * Turns a circle by `angle` in its middle and less and less towards `radius`. What is turned out of the box of the layer or control is cut
 * off: a circle that goes beyond it needs larger bounds.
 * @param angle -8 pi..8 pi.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_swirl(LnvVec2 center, float radius, float angle);

/**
 * A magnifying glass: a circle that shows what is around another place, or around its own middle, larger. Towards its rim the picture
 * gets back to its own size, as in a thick lens. For the `backdropFilter` of a round popup next to a finger that selects text or picks a colour.
 * It enlarges the pixels that are there, so it is clear up to about 2; for more the content has to be drawn again (`MirrorView`).
 * @param place What is shown in the middle.
 * @param center Middle of the circle.
 * @param radius Of the circle.
 * @param zoom 1..16; 1 shows `place` as it is.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_magnify(LnvVec2 place, LnvVec2 center, float radius, float zoom);

/* ---- Looks of screens and lenses ------------------------------------------------------------------ */

/**
 * The corners take on `color`.
 * @param amount 0..1.
 * @param radius Where it begins, as a share of the way from the middle to a corner, 0..2.
 * @param softness How much further out it is complete, in the same shares, 0..2.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_vignette(float amount, float radius, float softness, LnvColor8 color);

/**
 * Red and blue edges towards the corners, as a cheap lens makes them.
 * @param amount How far red and blue are moved in the corners, 0..64.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_chromatic_aberration(float amount);

/**
 * Squares of one colour each.
 * @param cell Size of a square, 0..256.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_pixelate(float cell);

/**
 * A panel of round lamps. Dark places between them are transparent: put something black behind.
 * @param cell From one lamp to the next, 0..256.
 * @param gap Between two lamps, 0..cell.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_dots(float cell, float gap);

/**
 * Dark horizontal lines.
 * @param spacing From one line to the next, >= 1. Where that is less than two pixels, everything gets evenly darker instead.
 * @param strength 0..1.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_scanlines(float spacing, float strength);

/**
 * Strips slip sideways and the colours come apart.
 * @param amount 0..1.
 * @param seed Another one is another moment: change it a few times per second while the glitch lasts.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_glitch(float amount, uint32_t seed);

/* ---- Corrections ---------------------------------------------------------------------------------- */

/**
 * Makes edges stand out: adds `amount` times the difference to a blur of `sigma`.
 * @param amount 0..10; -1..0 makes the picture softer.
 * @param sigma 0..64; about 1 for a photo.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_sharpen(float amount, float sigma);

/**
 * Hue, saturation and lightness.
 * @param hue Angle by which all hues are turned.
 * @param saturation -1 (grey)..1 (twice as much).
 * @param lightness -1 (black)..1 (white).
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_hsl(float hue, float saturation, float lightness);

/**
 * Any filter of 3 x 3 pixels: each becomes the sum of its neighbours times `kernel`, divided by `divisor`, plus `bias`. Works on colours without
 * their alpha, which stays. Not interpolated in a useful way by transitions.
 * @param kernel Nine numbers, row by row from the top left; borrowed for the call. NULL: the picture stays as it is.
 * @param divisor 0 = the sum of the kernel, or 1 if that is 0.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership Borrows `kernel` for the call.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_convolve(const float *kernel, float divisor, float bias);

/**
 * Makes a colour transparent, such as the green behind an actor.
 * @param similarity How far from `key` a hue is still taken away completely, 0..1; about 0.2.
 * @param softness How much further the picture is complete, 0..1; about 0.1.
 * @param spill How much further it loses some of its colour, so that no green light is left on the edges, 0..1; about 0.1.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_chroma_key(LnvColor8 key, float similarity, float softness, float spill);

/**
 * Moves each colour towards `ground`, just as far as text of the colour `text` needs to be read on it; what is dark or light enough
 * stays as it is. After a blur in the `backdropFilter` of glass that carries text, whatever is behind it.
 * @param text Colour of the text; its alpha is ignored, as that of `ground`.
 * @param ground Where the contrast is enough, black for light text and white for dark; with one that is not, all becomes `ground`.
 * @param ratio Contrast after WCAG, 1..21: 4.5 for text, 3 for icons and large letters. Below 2 the effect fades out, and 1 is none.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_legible(LnvColor8 text, LnvColor8 ground, float ratio);

/* ---- Shapes --------------------------------------------------------------------------------------- */

/**
 * Raised edges with light and shadow, along the shape of the picture's alpha.
 * @param size Width of the edge, 0..64; 0 = none.
 * @param angle Where the light comes from: -3 pi / 4 is the top left.
 * @param highlight 0..1.
 * @param shadow 0..1.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_bevel(float size, float angle, float highlight, float shadow);

/**
 * What is bright becomes opaque and what is dark transparent. On a layer that is blended with LNV_CANVAS_BLEND_DST_IN: a mask that
 * hides by brightness.
 * @return The effect, for a list of filters. Numbers outside of the range are clamped.
 * @ownership None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvFilterOp lnv_effect_luminance_to_alpha(void);

LNV_EXTERN_C_END

#endif /* LUNIVECT_RENDER2D_EFFECTS_H */
