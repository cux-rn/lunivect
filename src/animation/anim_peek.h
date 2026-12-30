/*
 * Lunivect Animation - what the UI has to know of its animations and cannot learn from the callbacks (RFC-0011 §4.4).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_ANIMATION_ANIM_PEEK_H
#define LUNIVECT_ANIMATION_ANIM_PEEK_H

#include "lunivect/animation.h"

/* What `anim` shows at the time that it has now, as a step would work it out; nothing is called or changed.
 * Returns false when it shows nothing: neither started nor sought, waiting without LNV_ANIM_FILL_BACKWARDS, over
 * without LNV_ANIM_FILL_FORWARDS (sought there, no duration, reduced motion, an absolute start long ago). */
bool lnv_anim_peek_(const LnvAnimDriver *driver, LnvAnim anim, LnvAnimValue *out_value);

/* A value as numbers that can be added to each other, and back. Unused ones are 0; a color is in `cs`, with its alpha. */
void lnv_anim_value_to_channels_(const LnvAnimValue *v, LnvAnimColorSpace cs, float out_ch[6]);
LnvAnimValue lnv_anim_channels_to_value_(LnvAnimValueType type, LnvAnimColorSpace cs, const float ch[6]);

/* Whether the callback comes from lnv_anim_finish, and not from a step or lnv_anim_seek that has reached the end. */
bool lnv_anim_is_finishing_(const LnvAnimDriver *driver, LnvAnim anim);

/* `fn` is called by lnv_anim_destroy when `info->anim` is gone, and may do what a callback of an animation may.
 * It is not called for what the driver recycles by itself (LNV_ANIM_AUTO_DESTROY), nor by lnv_anim_driver_destroy. */
void lnv_anim_driver_on_destroy_(LnvAnimDriver *driver, LnvAnimCallbackFn fn, void *user);

/* `fn` is called at the end of lnv_anim_play, and of a lnv_anim_retarget that makes what was over go on, with `user` of the
 * function above: lnv_anim_seek tells the animation's own on_update where it has gone, and this is the same for the beginning. */
void lnv_anim_driver_on_play_(LnvAnimDriver *driver, LnvAnimCallbackFn fn);

#endif /* LUNIVECT_ANIMATION_ANIM_PEEK_H */
