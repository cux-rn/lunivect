/*
 * Lunivect UI - the frame of a VideoView. In its own file, as programs that never show one are linked without what draws it.
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

LnvResult lnv_video_view_set_frame(LnvUi *ui, LnvNode node, const LnvGpuYuvFrame *frame, uint32_t display_width, uint32_t display_height)
{
    return lnv_wvv_set_frame_(ui, node, frame, display_width, display_height, lnv_canvas_draw_yuv);
}
