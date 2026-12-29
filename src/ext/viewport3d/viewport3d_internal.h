/*
 * Lunivect Ext::Viewport3D - what a view keeps (T6-VAL-01, RFC-0024 section 5). For viewport3d.c and its tests.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_VIEWPORT3D_INTERNAL_H
#define LUNIVECT_VIEWPORT3D_INTERNAL_H

#include "../../scene3d/s3d_internal.h"
#include "../../ui/ui_late.h"

#include "lunivect/ext/viewport3d.h"

typedef struct LnvV3dPose_ {
    LnvVec3 target;
    float distance, yaw, pitch;
} LnvV3dPose_;

typedef enum LnvV3dStart_ {
    LNV_V3D_START_NONE_ = 0,     /* no camera has been set: all of the scene, once there is something in it */
    LNV_V3D_START_AUTO_,         /* that was done */
    LNV_V3D_START_FIT_,
    LNV_V3D_START_ORBIT_,
    LNV_V3D_START_CAMERA_
} LnvV3dStart_;

/* Not drawn again for so long: only the picture stays. The next one is made in targets that are new, and with Direct3D 12 that costs a
 * frame (6 ms at 2560 x 1440 with 4 samples, RFC-0024 section 5.5): nobody shall meet that between two turns of the hand. */
#define LNV_V3D_IDLE_NS (10 * LNV_NS_PER_SEC)

typedef enum LnvV3dMotion_ { LNV_V3D_RESTS_ = 0, LNV_V3D_GOES_, LNV_V3D_GLIDES_ } LnvV3dMotion_;
typedef enum LnvV3dHand_ { LNV_V3D_HAND_NONE_ = 0, LNV_V3D_HAND_TURNS_, LNV_V3D_HAND_PANS_ } LnvV3dHand_;

typedef struct LnvViewport3DState_ {
    LnvUi *ui;
    LnvNode node;

    LnvScene3D *scene;
    LnvWatch_ watch;             /* in the list of `scene` */
    LnvS3dNode camera;           /* of the scene, instead of the one below; 0: none */
    LnvViewport3DConfig config;
    LnvViewport3DRenderHook hook;
    void *hook_user;

    LnvV3dPose_ pose;            /* where the camera is */
    LnvR3dCamera lens;           /* all but `view`, which is made from `pose` unless `exact` */
    float ortho_distance;        /* `lens.ortho_width` is that at this distance */
    bool exact;                  /* `lens.view` is what lnv_viewport3d_set_camera was given */
    float min_distance, max_distance; /* <= 0: from `extent` */
    float extent;                /* radius of what was fitted */

    LnvV3dStart_ start;          /* what Home goes back to */
    LnvV3dPose_ start_pose;
    LnvR3dCamera start_lens;
    LnvR3dBounds start_box;
    bool touched;                /* moved by hand since: another size of the view does not fit it again */
    float fitted_aspect;         /* 0: it is to be fitted when the size is known */

    LnvV3dMotion_ motion;
    LnvV3dPose_ from, to;        /* GOES */
    bool to_exact;
    int64_t motion_ns;
    bool glide_pans;
    LnvVec2 speed;               /* DIP per second */

    LnvV3dHand_ hand;
    bool hand_drags;             /* it has moved far enough not to be a click */
    uint64_t hand_id;
    LnvVec2 hand_at;             /* local */
    LnvVec2 hand_moved;          /* since `hand_ns` */
    int64_t hand_ns;

    LnvGpuDevice *device;        /* of `texture` */
    LnvGpuTexture texture;
    uint32_t w, h, msaa;         /* of `texture` */
    uint32_t want_w, want_h;     /* what it should be now */
    uint64_t generation;         /* of the device, when it was drawn */
    int64_t made_ns;
    LnvUiLate_ late;             /* for a texture of the new size */
    LnvUiLate_ idle;             /* to let go of what the picture was made in, while the picture stays */
    int64_t drawn_ns;
    uint64_t stamp;              /* of the last frame, in LnvRender3D; 0: that is gone */
    bool dirty;                  /* it has to be drawn again */
    bool inside;                 /* `prepare` runs: that asks for the next frame by itself */
    bool failed;                 /* and it is in the log */
} LnvViewport3DState_;

#endif /* LUNIVECT_VIEWPORT3D_INTERNAL_H */
