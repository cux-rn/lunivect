/*
 * Lunivect Scene3D - 3D scene graph, hierarchy transforms, skeletal skinning,
 * 3D animation clips, asset bundles, and Render3D submission (T6-S3D-01, RFC-0024 §3).
 * SPDX-License-Identifier: MIT
 *
 * @stability experimental
 */
#ifndef LUNIVECT_SCENE3D_H
#define LUNIVECT_SCENE3D_H

#include "lunivect/animation.h"
#include "lunivect/render3d.h"

LNV_EXTERN_C_BEGIN

/* ==== Objects & Handle Tags =================================================================== */

typedef struct LnvScene3D LnvScene3D; /* system object, owner-thread of Render3D device */

typedef struct LnvS3dNode  { uint64_t id; } LnvS3dNode;
typedef struct LnvS3dSkin  { uint64_t id; } LnvS3dSkin;
typedef struct LnvS3dClip  { uint64_t id; } LnvS3dClip;
typedef struct LnvS3dAsset { uint64_t id; } LnvS3dAsset;

/* Handle type tags (low 8 bits). Scene3D owns 0xA0..0xAF (07-memory-and-lifetime.md §1). */
#define LNV_HANDLE_TAG_S3D_NODE  0xA1u
#define LNV_HANDLE_TAG_S3D_SKIN  0xA2u
#define LNV_HANDLE_TAG_S3D_CLIP  0xA3u
#define LNV_HANDLE_TAG_S3D_ASSET 0xA4u

/* Fixed limits (RFC-0024 §3.1, §3.3). */
#define LNV_S3D_MAX_NODES           65536u
#define LNV_S3D_MAX_HIERARCHY_DEPTH 128u
#define LNV_S3D_MAX_CLIP_CHANNELS   16384u

/* ==== Scene Lifecycle & Transform Types ======================================================= */

/** Creation options for LnvScene3D. Initialize with lnv_s3d_desc_init(). @stability experimental */
typedef struct LnvS3dDesc {
    uint32_t size;          /* = sizeof(LnvS3dDesc) */
    uint32_t initial_nodes; /* 0 -> 256; pre-reserved pool capacity */
    uint32_t max_nodes;     /* 0 -> LNV_S3D_MAX_NODES (65536) */
} LnvS3dDesc;

LNV_INLINE LnvS3dDesc lnv_s3d_desc_init(void)
{
#ifdef __cplusplus
    LnvS3dDesc d = {};
#else
    LnvS3dDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvS3dDesc);
    return d;
}

/** Local TRS transform for a scene node. Initialize with lnv_s3d_transform_init(). @stability experimental */
typedef struct LnvS3dTransform {
    LnvVec3 translation;
    LnvQuat rotation; /* unit quaternion; zero treated as identity */
    LnvVec3 scale;    /* {1,1,1} default */
} LnvS3dTransform;

LNV_INLINE LnvS3dTransform lnv_s3d_transform_init(void)
{
#ifdef __cplusplus
    LnvS3dTransform t = {};
#else
    LnvS3dTransform t = {0};
#endif
    t.rotation.w = 1.0f;
    t.scale.x = 1.0f;
    t.scale.y = 1.0f;
    t.scale.z = 1.0f;
    return t;
}

/**
 * Create an LnvScene3D bound to `r3d`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_scene`; destroy with lnv_s3d_destroy before `r3d`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_create(LnvRender3D *r3d, const LnvS3dDesc *desc, LnvScene3D **out_scene);

/**
 * Destroy `scene` and all owned nodes, skins, clips, and asset wrappers.
 * @return void.
 * @ownership Releases `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API void lnv_s3d_destroy(LnvScene3D *scene);

/* ==== Node Hierarchy & Transforms ============================================================= */

/**
 * Create a node under `parent_or_zero` (`{0}` = root level).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_node` within `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_create(LnvScene3D *scene, LnvS3dNode parent_or_zero, const char *name,
                                      LnvS3dNode *out_node);

/**
 * Destroy `node` and its entire subtree recursively. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `node` and its descendants.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API void lnv_s3d_node_destroy(LnvScene3D *scene, LnvS3dNode node);

/**
 * Reparent `node` under `new_parent_or_zero`. Rejects cycles and depth > LNV_S3D_MAX_HIERARCHY_DEPTH.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_set_parent(LnvScene3D *scene, LnvS3dNode node, LnvS3dNode new_parent_or_zero);

/**
 * Set local TRS transform of `node` and mark its subtree dirty.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene` and `trs`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_set_trs(LnvScene3D *scene, LnvS3dNode node, const LnvS3dTransform *trs);

/**
 * Read local TRS transform of `node`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`; writes `*out_trs`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_get_trs(const LnvScene3D *scene, LnvS3dNode node, LnvS3dTransform *out_trs);

/**
 * Compute/fetch up-to-date world matrix of `node`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`; writes `*out_world`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_get_world_matrix(LnvScene3D *scene, LnvS3dNode node, LnvMat4 *out_world);

/**
 * Set visibility of `node` (does not hide children unless they are also hidden).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_set_visible(LnvScene3D *scene, LnvS3dNode node, bool visible);

/**
 * Find the first node matching exact `name`. Returns LNV_ERR_NOT_FOUND if absent.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene` and `name`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_find_by_name(const LnvScene3D *scene, const char *name, LnvS3dNode *out_node);

/* ==== Node Components & Skeletal Skinning ===================================================== */

/**
 * Attach (or clear with `mesh == {0}`) a mesh and per-submesh materials to `node`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `mesh` and `submesh_materials` (copied).
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_set_mesh(LnvScene3D *scene, LnvS3dNode node, LnvR3dMesh mesh,
                                        const LnvR3dMaterial *submesh_materials, uint32_t material_count);

/**
 * Attach (or clear with `{0}`) a skeletal skin binding to `node`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_set_skin(LnvScene3D *scene, LnvS3dNode node, LnvS3dSkin skin_or_zero);

/**
 * Set per-node morph target weights (up to LNV_R3D_MAX_MORPH_TARGETS).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene` and `weights`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_set_morph_weights(LnvScene3D *scene, LnvS3dNode node,
                                                 const float *weights, uint32_t count);

/**
 * Attach (or clear with NULL) a camera component to `node`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene` and `camera_or_null` (copied).
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_set_camera(LnvScene3D *scene, LnvS3dNode node, const LnvR3dCamera *camera_or_null);

/**
 * Attach (or clear with NULL) a dynamic light component to `node`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene` and `light_or_null` (copied).
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_node_set_light(LnvScene3D *scene, LnvS3dNode node, const LnvR3dLight *light_or_null);

/** Descriptor for creating an LnvS3dSkin. Initialize with lnv_s3d_skin_desc_init(). @stability experimental */
typedef struct LnvS3dSkinDesc {
    uint32_t          size;                  /* = sizeof(LnvS3dSkinDesc) */
    const LnvS3dNode *joints;                /* required; 1 .. LNV_R3D_MAX_JOINTS (256) */
    const LnvMat4    *inverse_bind_matrices; /* optional; NULL -> identity per joint */
    uint32_t          joint_count;
    LnvS3dNode        skeleton_root;         /* optional {0} */
} LnvS3dSkinDesc;

LNV_INLINE LnvS3dSkinDesc lnv_s3d_skin_desc_init(void)
{
#ifdef __cplusplus
    LnvS3dSkinDesc d = {};
#else
    LnvS3dSkinDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvS3dSkinDesc);
    return d;
}

/**
 * Create a skeletal skin binding referencing `desc->joints`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_skin` within `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_skin_create(LnvScene3D *scene, const LnvS3dSkinDesc *desc, LnvS3dSkin *out_skin);

/**
 * Destroy a skeletal skin handle. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `skin`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API void lnv_s3d_skin_destroy(LnvScene3D *scene, LnvS3dSkin skin);

/* ==== 3D Animation Clips ====================================================================== */

typedef uint32_t LnvS3dAnimPath;
#define LNV_S3D_ANIM_TRANSLATION 0u /* float[3] */
#define LNV_S3D_ANIM_ROTATION    1u /* float[4] xyzw unit quaternion (slerp) */
#define LNV_S3D_ANIM_SCALE       2u /* float[3] */
#define LNV_S3D_ANIM_WEIGHTS     3u /* float[morph_count] (<= LNV_R3D_MAX_MORPH_TARGETS) */

typedef uint32_t LnvS3dAnimInterp;
#define LNV_S3D_INTERP_LINEAR      0u
#define LNV_S3D_INTERP_STEP        1u
#define LNV_S3D_INTERP_CUBICSPLINE 2u /* glTF 2.0: [in_tangent, value, out_tangent] per keyframe */

/** One animated channel targeting a node property. @stability experimental */
typedef struct LnvS3dAnimChannelDesc {
    LnvS3dNode       target_node;
    LnvS3dAnimPath   path;
    LnvS3dAnimInterp interpolation;
    const float     *times_sec;      /* monotonically non-decreasing, length == keyframe_count */
    const float     *values;         /* packed floats; stride = components * (CUBICSPLINE ? 3 : 1) */
    uint32_t         keyframe_count; /* >= 1 */
    uint32_t         morph_count;    /* used only when path == WEIGHTS; 1..8 */
} LnvS3dAnimChannelDesc;

/** Descriptor for creating an LnvS3dClip. Initialize with lnv_s3d_clip_desc_init(). @stability experimental */
typedef struct LnvS3dClipDesc {
    uint32_t                     size;          /* = sizeof(LnvS3dClipDesc) */
    const char                  *name;          /* optional, copied */
    const LnvS3dAnimChannelDesc *channels;
    uint32_t                     channel_count; /* <= LNV_S3D_MAX_CLIP_CHANNELS (16384) */
} LnvS3dClipDesc;

LNV_INLINE LnvS3dClipDesc lnv_s3d_clip_desc_init(void)
{
#ifdef __cplusplus
    LnvS3dClipDesc d = {};
#else
    LnvS3dClipDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvS3dClipDesc);
    return d;
}

/** Playback parameters for lnv_s3d_clip_play. Initialize with lnv_s3d_clip_play_desc_init(). @stability experimental */
typedef struct LnvS3dClipPlayDesc {
    uint32_t         size;      /* = sizeof(LnvS3dClipPlayDesc) */
    LnvAnimClock     clock;     /* UI / CONTENT / SIMULATION / MANUAL */
    LnvAnimDirection direction; /* ALTERNATE holds end on non-loop; ALTERNATE_REVERSE starts reversed */
    LnvAnimFillMode  fill_mode; /* NONE/BACKWARDS stop without holding final frame; FORWARDS/BOTH hold */
    float            speed;     /* 0 -> 1.0f; negative plays backward from duration to 0 when !loop */
    float            weight;    /* blend weight in [0,1]; <= 0 -> 1.0f */
    bool             loop;
} LnvS3dClipPlayDesc;

LNV_INLINE LnvS3dClipPlayDesc lnv_s3d_clip_play_desc_init(void)
{
#ifdef __cplusplus
    LnvS3dClipPlayDesc d = {};
#else
    LnvS3dClipPlayDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvS3dClipPlayDesc);
    d.clock = LNV_ANIM_CLOCK_CONTENT;
    d.direction = LNV_ANIM_DIR_NORMAL;
    d.fill_mode = LNV_ANIM_FILL_BOTH;
    d.speed = 1.0f;
    d.weight = 1.0f;
    return d;
}

/**
 * Create a 3D animation clip copying keyframe channels.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_clip` within `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_clip_create(LnvScene3D *scene, const LnvS3dClipDesc *desc, LnvS3dClip *out_clip);

/**
 * Destroy a 3D animation clip. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `clip`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API void lnv_s3d_clip_destroy(LnvScene3D *scene, LnvS3dClip clip);

/**
 * Query total duration of `clip` in seconds (max keyframe time across channels).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`; writes `*out_duration_sec`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_clip_duration(const LnvScene3D *scene, LnvS3dClip clip, double *out_duration_sec);

/**
 * Start or update playback of `clip`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene` and `desc`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_clip_play(LnvScene3D *scene, LnvS3dClip clip, const LnvS3dClipPlayDesc *desc);

/**
 * Stop playback of `clip`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_clip_stop(LnvScene3D *scene, LnvS3dClip clip);

/**
 * Sample `clip` at `time_sec` and apply channels with `blend_weight` to target nodes immediately.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_clip_sample(LnvScene3D *scene, LnvS3dClip clip, double time_sec, float blend_weight);

/* ==== Scene Update, Submission & Asset Bundles ================================================ */

/**
 * Advance all playing non-MANUAL animation clips by `dt_sec` and update dirty world transforms.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_update(LnvScene3D *scene, double dt_sec);

/**
 * Advance/set clips bound to `clock` using `time_ns` (matches Animation clock domains) and update transforms.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_update_clock(LnvScene3D *scene, LnvAnimClock clock, int64_t time_ns);

/**
 * Whether a clip that plays on `clock` still has something to run: whether lnv_s3d_update_clock has to be called again. A clip that has
 * ended and holds its last values (`fill_mode`) has not.
 * @return Whether there is one; false for NULL and on another thread.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API bool lnv_s3d_is_playing(const LnvScene3D *scene, LnvAnimClock clock);

/**
 * Update dirty transforms and submit all visible lights and meshes (incl. skinned/morphed) to `frame`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene` and `frame`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_submit(LnvScene3D *scene, LnvR3dFrame *frame);

/**
 * Convenience wrapper: begin Render3D frame (using `camera_node_or_zero` or `override_camera`),
 * call lnv_s3d_submit, and end the Render3D frame.
 * @return LNV_OK or Render3D/scene error.
 * @ownership Borrows `scene`, `target`, `override_camera`, `cmd`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_render(LnvScene3D *scene, const LnvR3dTarget *target, LnvS3dNode camera_node_or_zero,
                                 const LnvR3dCamera *override_camera, LnvGpuCommandBuffer *cmd);

/**
 * Query the root node of an imported `asset`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_asset_root(const LnvScene3D *scene, LnvS3dAsset asset, LnvS3dNode *out_root);

/**
 * What all visible meshes of the scene fit into, in the space of the scene: for a camera that shows all of it.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (no visible mesh; the box is zeroed), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_bounds(LnvScene3D *scene, LnvR3dBounds *out_world_bounds);

/**
 * Compute world-space bounding box of all meshes under `asset`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_asset_bounds(LnvScene3D *scene, LnvS3dAsset asset, LnvR3dBounds *out_world_bounds);

/**
 * Query the number of animation clips owned by `asset`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_asset_clip_count(const LnvScene3D *scene, LnvS3dAsset asset, uint32_t *out_count);

/**
 * Retrieve the `index`-th animation clip handle owned by `asset`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `scene`.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API LnvResult lnv_s3d_asset_clip_at(const LnvScene3D *scene, LnvS3dAsset asset, uint32_t index, LnvS3dClip *out_clip);

/**
 * Destroy `asset` and all owned nodes, skins, clips, materials, meshes, and GPU textures/samplers
 * in strict reverse creation order. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `asset` and its owned resources.
 * @thread owner thread of `r3d`
 * @stability experimental
 */
LNV_API void lnv_s3d_asset_destroy(LnvScene3D *scene, LnvS3dAsset asset);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SCENE3D_H */
