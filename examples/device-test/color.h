/*
 * The page for colours (RFC-0055): the same colours as sRGB has them and as Display P3 has them, light above white, and a film in HDR. What
 * the eye cannot tell is measured: the same things are drawn into a texture, read back and compared with what the standards say.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_COLOR_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_COLOR_H

#include "system.h"

LNV_EXTERN_C_BEGIN

/* The film: an evening with a sun, and four patches below it whose light is known. In BT.2020, 10 bits, two planes (P010). */
#define DT_HDR_W 480u
#define DT_HDR_H 270u
#define DT_HDR_FPS 60u
#define DT_HDR_FRAMES 120u
#define DT_HDR_PATCHES 4u
#define DT_HDR_PQ 0u
#define DT_HDR_HLG 1u
/* Picture `at` of DT_HDR_FRAMES. The strides are in bytes; `chroma` is half as high and has pairs of Cb and Cr. */
void dt_hdr_picture(uint32_t at, uint32_t curve, uint8_t *luma, size_t luma_stride, uint8_t *chroma, size_t chroma_stride);
/* The middle of a patch, 0..1 of the picture, and what a window with wide colours makes of it: linear, 1 = white (203 cd/m2). */
LnvVec2 dt_hdr_patch(uint32_t patch, double out_light[3]);

LnvResult dt_color_register(DtPages *p);       /* before the layout is made */
void dt_color_begin(DtPages *p);               /* when there is a store */
LnvResult dt_color_create(DtPages *p);         /* when there are the nodes */
/* Who draws. `film`: where it may be written, copied; NULL: nowhere; `record` writes it, on a thread of its own. Without either the film is
 * one picture, made here. Borrows the others. */
void dt_color_set(DtPages *p, LnvGpuDevice *gpu, const char *film, LnvResult (*record)(const char *path));
void dt_color_end(DtPages *p);                 /* before the UI and the GPU go */
void dt_color_lost(DtPages *p, bool lost);     /* the GPU device; false: there is a new one */
/* The page is open now, or not any more. */
void dt_color_open(DtPages *p, bool open);
/* What the display and the window have now: when it changes, the page says so, and the report. `space`: LnvGpuColorSpace. */
void dt_color_tell(DtPages *p, const LnvWindowDisplayColor *display, LnvGpuColorSpace space);
/* Before frame `frame` of the window, which is seen at `present_ns`; 0: now. True: the film plays, and wants the next one, too. */
bool dt_color_frame(DtPages *p, uint64_t frame, int64_t present_ns);
void dt_color_late(DtPages *p);                                            /* write which frames of the first seconds came late */
void dt_color_shown(DtPages *p, uint64_t frame, int64_t given_ns, int64_t shown_ns); /* that one was */
void dt_color_wide(DtPages *p, bool wide);                /* the switch on the page */

/* Draws the colours, the light and the film into textures and compares what is read back. False: it could not be drawn, and `out_why` says
 * where it stopped. Needs a GPU that has no frame open. */
typedef struct DtColorProof {
    uint32_t looked, wrong;      /* values */
    double worst;                /* how far the worst of them is off: 1 = as far as is allowed */
    char at[96];                 /* which one that is */
} DtColorProof;
bool dt_color_prove(DtPages *p, DtColorProof *out, const char **out_why);

/* For --self-test, color_steps.c: as dt_system_step. */
DtSystemStep dt_color_step(DtPages *p, uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what));

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_COLOR_H */
