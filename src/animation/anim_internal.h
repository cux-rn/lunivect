/*
 * Lunivect Animation - internal helpers shared between anim_math.c and anim_driver.c.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_ANIM_INTERNAL_H
#define LUNIVECT_ANIM_INTERNAL_H

#include "lunivect/animation.h"

bool lnv_anim_value_is_valid_(const LnvAnimValue *v);
bool lnv_anim_value_equal_(const LnvAnimValue *a, const LnvAnimValue *b);
uint32_t lnv_anim_value_channels_(LnvAnimValueType type);

/* Convert an LnvAnimValue to/from up to 6 scalar channels in the chosen color space (premultiplied
 * for COLOR) so analytical springs solve all components in a uniform representation. */
void lnv_anim_value_to_channels_(const LnvAnimValue *v, LnvAnimColorSpace cs, float out_ch[6]);
LnvAnimValue lnv_anim_channels_to_value_(LnvAnimValueType type, LnvAnimColorSpace cs, const float ch[6]);

#endif /* LUNIVECT_ANIM_INTERNAL_H */
