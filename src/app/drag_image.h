/*
 * Lunivect App - the picture of a drag for the system (RFC-0040 §3.4). Not installed.
 * SPDX-License-Identifier: MIT
 *
 * It is drawn when the drag begins, long before the pointer leaves the window as a rule, and read back when the GPU is done with it.
 * Nobody waits for it: a drag that leaves earlier has no picture.
 */
#ifndef LUNIVECT_SRC_APP_DRAG_IMAGE_H
#define LUNIVECT_SRC_APP_DRAG_IMAGE_H

#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

#define LNV_APP_DRAG_IMAGE_MAX_ 256u     /* pixels; more than that lnv_platform_start_drag does not take */

/* All zero: there is none, and nobody wants one. */
typedef struct LnvAppDragImage_ {
    LnvUi *ui;                           /* whose drag it is; NULL: none */
    LnvViewportId viewport;              /* where it is */
    LnvGpuDevice *device;
    LnvGpuTexture texture;
    LnvGpuBuffer pixels;
    LnvGpuFormat format;
    uint64_t frame;                      /* that draws it; 0: not yet */
    uint64_t generation;                 /* of the device */
    uint32_t width, height, pitch;
    LnvVec2 hotspot;                     /* pixels */
} LnvAppDragImage_;

/* A drag of `ui` has begun that will want one. It replaces the last one. */
void lnv_app_drag_image_want_(LnvAppDragImage_ *im, LnvGpuDevice *device, LnvUi *ui, LnvViewportId viewport);

/* Draws it if that has not been done, or if the device has been lost since, between lnv_gpu_begin_frame and the submitting of `cmd`, while
 * no canvas is open. `format`: that of the window, so that nothing new has to be compiled for it if possible. Without success there will
 * be none. */
void lnv_app_drag_image_draw_(LnvAppDragImage_ *im, LnvRender2D *render2d, LnvGpuCommandBuffer *cmd, LnvGpuFormat format, float scale);

/* The pixels, if they are there: RGBA with straight alpha, `width` * 4 bytes in a row. NULL: not yet, or never. The caller frees
 * `out_bytes` of align 1. Never waits. */
uint8_t *lnv_app_drag_image_read_(const LnvAppDragImage_ *im, const LnvAllocator *alloc, size_t *out_bytes);

/* Nobody wants it any more. */
void lnv_app_drag_image_drop_(LnvAppDragImage_ *im);

/* `gone`: the UI has been destroyed. Else drops it if the drag is over. */
void lnv_app_drag_image_tidy_(LnvAppDragImage_ *im, bool gone);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_DRAG_IMAGE_H */
