/*
 * Lunivect Ext::Viewport3D - a widget that shows an LnvScene3D and lets it be turned, moved and zoomed.
 * RFC-0024 section 5.
 * SPDX-License-Identifier: MIT
 *
 * The least that is needed:
 *
 *   lnv_ui_register_widget_viewport3d(ui);
 *   lnv_node_create(ui, LNV_WIDGET_VIEWPORT3D, &view);
 *   lnv_node_append(ui, parent, view);
 *   lnv_viewport3d_bind(ui, view, scene, (LnvS3dNode){0});
 *
 * The view then shows all of the scene, and draws it again whenever something in it changes: a node that is moved, a material, a light,
 * a clip that plays on LNV_ANIM_CLOCK_UI. Nothing has to be called for that, and while nothing changes nothing is drawn.
 */
#ifndef LUNIVECT_EXT_VIEWPORT3D_H
#define LUNIVECT_EXT_VIEWPORT3D_H

#include "lunivect/scene3d.h"
#include "lunivect/ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * A camera that looks at a point and goes around it. +Y is up.
 * @stability experimental
 */
typedef struct LnvViewport3DOrbit {
    LnvVec3 target;          /* what the camera looks at and turns around */
    float   distance;        /* > 0; from the camera to `target` */
    float   yaw_rad;         /* 0: from +Z; to the right is positive, so that pi / 2 is from +X */
    float   pitch_rad;       /* from above is positive; stays within 89 degrees */
    float   min_distance;    /* how near and how far the wheel, fingers and keys can go; <= 0: a hundredth of the size of what was */
    float   max_distance;    /* fitted, or of `distance` if nothing was; <= 0: a hundred times that */
} LnvViewport3DOrbit;

/**
 * Called after the scene has been handed to `frame` and before that is drawn, for what is not in the scene: draw meshes and particles, add
 * lights. As in `draw` of a widget nothing in the UI can be changed. It runs whenever the view is drawn; for another frame call
 * lnv_viewport3d_invalidate from somewhere else, or set `renderMode` to continuous.
 * @thread ui-thread
 * @ownership Borrows `frame` for the call.
 * @stability experimental
 */
typedef void (*LnvViewport3DRenderHook)(LnvR3dFrame *frame, void *user);

/** How a view is drawn. Initialize with lnv_viewport3d_config_init(). @stability experimental */
typedef struct LnvViewport3DConfig {
    uint32_t           size;           /* = sizeof(LnvViewport3DConfig) */
    LnvR3dEnv          env;            /* what lights the scene from all sides; {0}: a weak neutral light, enough together with a light of
                                          the scene. It must belong to the Render3D of the scene */
    float              env_intensity;  /* <= 0 -> 1 */
    bool               draw_skybox;    /* show `env` behind the scene, instead of the background of the widget */
    LnvR3dShadowConfig shadows;        /* max_distance 0: as far as the camera sees what it looks at */
    LnvR3dPostProcess  post;
} LnvViewport3DConfig;

LNV_INLINE LnvViewport3DConfig lnv_viewport3d_config_init(void)
{
#ifdef __cplusplus
    LnvViewport3DConfig c = {};
#else
    LnvViewport3DConfig c = {0};
#endif
    c.size = (uint32_t)sizeof(LnvViewport3DConfig);
    c.shadows = lnv_r3d_shadow_config_init();
    c.shadows.max_distance = 0.0f;
    c.post = lnv_r3d_post_process_init();
    return c;
}

/**
 * Show `scene`. The scene stays the application's: destroy it when it likes, before or after the node; the view is empty then.
 * If no camera has been set yet, the view looks at all of the scene, as soon as there is something in it.
 * `camera_or_zero`: a node of the scene with a camera to look through. The user cannot move that one, so `controller` does nothing. When
 * the node is destroyed the view has its own camera again.
 * Clips that play on LNV_ANIM_CLOCK_UI are advanced by the view while it can be seen. Do not call lnv_s3d_update for them as well.
 * @thread ui-thread
 * @ownership Borrows `scene_or_null` until it is destroyed, the node is destroyed, or another one is bound.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D; the scene is on another GPU device than the UI), LNV_ERR_STALE_HANDLE
 *         (`node` or `camera_or_zero` is gone), LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_bind(LnvUi *ui, LnvNode node, LnvScene3D *scene_or_null, LnvS3dNode camera_or_zero);

/**
 * How the scene is lit and what is done with the picture.
 * @thread ui-thread
 * @ownership Copies `*config`; the environment must stay alive while the view uses it.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D; `config` NULL or without its size), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_set_config(LnvUi *ui, LnvNode node, const LnvViewport3DConfig *config);

/**
 * Draw more than the scene: see LnvViewport3DRenderHook.
 * @thread ui-thread
 * @ownership Borrows `user` until the node is destroyed or another hook is set.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D), LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw), or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_set_render_hook(LnvUi *ui, LnvNode node, LnvViewport3DRenderHook hook_or_null, void *user);

/**
 * Draw the scene again in the next frame. Only for what the scene does not know about: what a render hook draws, and textures whose pixels
 * have been changed. Everything else is noticed.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D), LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw), or
 *         LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_invalidate(LnvUi *ui, LnvNode node);

/**
 * Where the camera is, as a point that it looks at and a way around it. That is also where a double click and the Home key go back to.
 * `animate`: move there in a quarter of a second; at once if there is to be less motion.
 * @thread ui-thread
 * @ownership Copies `*orbit`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D; not finite; `distance` not above 0; `max_distance` below `min_distance`),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_set_orbit(LnvUi *ui, LnvNode node, const LnvViewport3DOrbit *orbit, bool animate);

/**
 * Where the camera is now; while it moves, that is somewhere on the way. After lnv_viewport3d_set_camera it is the nearest orbit, which has
 * no roll. `min_distance` and `max_distance` are the limits in use.
 * @thread ui-thread
 * @ownership Writes `*out_orbit`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_get_orbit(const LnvUi *ui, LnvNode node, LnvViewport3DOrbit *out_orbit);

/**
 * Any camera, for an application that moves it by itself (`controller` "none"), or for another angle of view or a parallel projection. With
 * a controller, the user goes on from there. `aspect` 0: that of the view. `z_near` 0: a hundredth of the distance to what the camera looks
 * at; `z_far` 0: no end behind.
 * @thread ui-thread
 * @ownership Copies `*camera`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D; `camera` NULL, without its size, not finite, or with a `view` that cannot be
 *         inverted), LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_set_camera(LnvUi *ui, LnvNode node, const LnvR3dCamera *camera);

/**
 * The camera that the view is drawn with, with `aspect` and `z_near` filled in: enough to find what is under the mouse, or to put a label
 * at a place of the scene. If the view looks through a node of the scene, it is that camera.
 * @thread ui-thread
 * @ownership Writes `*out_camera`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_get_camera(const LnvUi *ui, LnvNode node, LnvR3dCamera *out_camera);

/**
 * Look at all of `world_bounds` from the side the camera is on, for example that of lnv_s3d_asset_bounds. Until the user moves the camera the
 * box stays in view whatever size the view gets; a double click and the Home key come back to it.
 * @thread ui-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Viewport3D; not finite; `max` below `min`), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_PRECONDITION (layout/draw), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_viewport3d_fit_bounds(LnvUi *ui, LnvNode node, LnvR3dBounds world_bounds, bool animate);

#ifdef __cplusplus
}
#endif

#endif /* LUNIVECT_EXT_VIEWPORT3D_H */
