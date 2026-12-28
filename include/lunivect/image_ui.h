/*
 * Lunivect - Optional header-only inline bridge between Lunivect::Image and UI AnimatedImage
 * (T6-FX-11, RFC-0049 §4).
 * SPDX-License-Identifier: MIT
 *
 * Pure LNV_INLINE helper: adds zero library targets and zero module dependency edges.
 * Include only in translation units that link both Lunivect::Image and Lunivect::UI.
 * @stability experimental
 */
#ifndef LUNIVECT_IMAGE_UI_H
#define LUNIVECT_IMAGE_UI_H

#include "lunivect/image.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

LNV_INLINE LnvResult lnv_img_ui_anim_next_(void *user, bool restart, LnvUiFrame *out_frame)
{
    LnvImageAnimation *anim = (LnvImageAnimation *)user;
    LnvImageFrame fr;
    LnvResult r;
    if (anim == NULL || out_frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (restart) {
        r = lnv_image_animation_rewind(anim);
        if (r != LNV_OK) return r;
    }
    r = lnv_image_animation_next(anim, &fr);
    if (r != LNV_OK) return r;
    out_frame->pixels = fr.pixels;
    out_frame->row_pitch = fr.stride;
    out_frame->duration_ns = fr.duration_ns;
    out_frame->dirty_x = fr.dirty_x;
    out_frame->dirty_y = fr.dirty_y;
    out_frame->dirty_width = fr.dirty_width;
    out_frame->dirty_height = fr.dirty_height;
    return LNV_OK;
}

LNV_INLINE void lnv_img_ui_anim_release_(void *user)
{
    lnv_image_animation_destroy((LnvImageAnimation *)user);
}

/**
 * Give `animation` to an `AnimatedImage` node, which plays it; NULL: the node has no picture. The one that the node had before is
 * destroyed. An animation that the node has already starts again. It has to be one with LNV_IMAGE_ALPHA_STRAIGHT, and the bytes of the
 * file that it was made from stay until the node has destroyed it.
 *
 * @thread ui-thread
 * @ownership On `LNV_OK` the node owns `animation` and destroys it when it is replaced or the node goes. After an error it still
 *            belongs to the caller, and the node keeps what it had.
 * @return LNV_OK or the error from `lnv_image_animation_info` / `lnv_animated_image_set_frames`.
 * @stability experimental
 */
LNV_INLINE LnvResult lnv_animated_image_set(LnvUi *ui, LnvNode node, LnvImageAnimation *animation)
{
    LnvImageAnimationInfo info;
    LnvUiFrames f;
    LnvResult r;
    if (animation == NULL) return lnv_animated_image_set_frames(ui, node, NULL);
    r = lnv_image_animation_info(animation, &info);
    if (r != LNV_OK) return r;
    f.size = (uint32_t)sizeof(LnvUiFrames);
    f.user = animation;
    f.width = info.width;
    f.height = info.height;
    f.loop_count = info.loop_count;
    f.next = lnv_img_ui_anim_next_;
    f.release = lnv_img_ui_anim_release_;
    return lnv_animated_image_set_frames(ui, node, &f);
}

LNV_EXTERN_C_END

#endif /* LUNIVECT_IMAGE_UI_H */
