/*
 * Lunivect Animation - what an animation shows before its first step, for the UI (RFC-0011 §4.4).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_ANIMATION_ANIM_PEEK_H
#define LUNIVECT_ANIMATION_ANIM_PEEK_H

#include "lunivect/animation.h"

/* What `anim` shows at the time that its clock has now, as a step would work it out; nothing is called or changed.
 * Returns false when it shows nothing: not started, paused, waiting without LNV_ANIM_FILL_BACKWARDS, or already over
 * without LNV_ANIM_FILL_FORWARDS (no duration, reduced motion, an absolute start long ago). */
bool lnv_anim_peek_(const LnvAnimDriver *driver, LnvAnim anim, LnvAnimValue *out_value);

#endif /* LUNIVECT_ANIMATION_ANIM_PEEK_H */
