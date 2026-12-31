/*
 * The five scenes of RFC-0057 §4: what an application can look like whose frames are measured. bench_frame_parts.c draws them into a
 * texture, frame_window.c in a window of an LnvApp, also on phones.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_BENCH_FRAME_SCENES_H
#define LUNIVECT_BENCH_FRAME_SCENES_H

#include "gallery_pages.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/render3d.h"
#include "lunivect/scene3d.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

enum { FP_ROWS = 10000, FP_COLS = 6, FP_ICONS = 200, FP_FILMS = 3, FP_SEG = 48, FP_RINGS = 36 };

struct FpScene;

/* One scene and what it needs. All of it is made new for each scene. Zeroed first, then from `ctx` to `h` are the caller's. */
typedef struct Fp {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    float w, h;                /* in DIP */
    LnvNode page;              /* the scene is in here; {0}: it fills the root (the gallery) */
    void (*step)(struct Fp *fp, float t);   /* what the application changes for the frame at `t` seconds */
    /* home */
    LnvGalleryState *gallery;
    LnvNode scroll;
    float scroll_range;
    /* table */
    LnvListModel rows;
    /* video */
    LnvNode film;
    LnvNode bar;
    LnvGpuYuvFrame films[FP_FILMS];
    /* view3d */
    LnvRender3D *r3d;
    LnvScene3D *scene3d;
    LnvR3dMesh ring;
    LnvR3dMaterial mat;
    LnvNode view;
} Fp;

typedef struct FpScene {
    const char *name;
    void (*make)(Fp *fp);
    void (*step)(Fp *fp, float t);
} FpScene;

/* The first thing that went wrong, and with what. */
extern LnvResult fp_result;
extern const char *fp_where;
bool fp_ok(LnvResult r, const char *what);

/* "table", "icons", "video", "view3d", and "home", which is last: it takes the whole window for itself. NULL: there is no such one. */
const FpScene *fp_scene(uint32_t index);

void fp_scene_make(Fp *fp, const FpScene *s);
/* After its nodes (or the UI) are gone; before the device. `fp->gallery` is to be freed when the UI is gone: free(). */
void fp_scene_destroy(Fp *fp);

LNV_EXTERN_C_END

#endif /* LUNIVECT_BENCH_FRAME_SCENES_H */
