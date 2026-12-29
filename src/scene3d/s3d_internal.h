/*
 * Lunivect Scene3D internal declarations (T6-S3D-01, RFC-0024 §3).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SCENE3D_INTERNAL_H
#define LUNIVECT_SCENE3D_INTERNAL_H

#include "lunivect/scene3d.h"
#include "lunivect/core/containers.h"
#include "lunivect/core/context.h"
#include "lunivect/core/memory.h"

#include "../core/watch.h"

#include <math.h>
#include <string.h>

#define LNV_S3D_MAX_NAME_LEN 128u

typedef struct LnvS3dNode_ {
    uint64_t self_id;
    uint64_t parent_id;
    uint64_t first_child_id;
    uint64_t next_sibling_id;
    uint64_t prev_sibling_id;
    uint32_t depth;

    LnvS3dTransform trs;
    LnvMat4 local_matrix;
    LnvMat4 world_matrix;
    bool local_dirty;
    bool world_dirty;
    bool visible;
    bool effective_visible;

    /* Components */
    LnvR3dMesh mesh;
    LnvR3dMaterial *submesh_materials;
    uint32_t material_count;

    LnvS3dSkin skin;

    float morph_weights[LNV_R3D_MAX_MORPH_TARGETS];
    uint32_t morph_count;

    bool has_camera;
    LnvR3dCamera camera;

    bool has_light;
    LnvR3dLight light;

    char *name;
    size_t name_bytes;

    /* Scratch blending accumulators for multi-clip animation sampling (steady-state zero alloc). */
    LnvVec3 anim_t;
    LnvQuat anim_r;
    LnvVec3 anim_s;
    float anim_w[LNV_R3D_MAX_MORPH_TARGETS];
    float anim_tw;
    float anim_rw;
    float anim_sw;
    float anim_ww;
    uint32_t anim_w_count;
} LnvS3dNode_;

typedef struct LnvS3dSkin_ {
    uint32_t joint_count;
    LnvS3dNode *joints;
    LnvMat4 *inverse_bind_matrices;
    LnvS3dNode skeleton_root;
} LnvS3dSkin_;

typedef struct LnvS3dAnimChannel_ {
    LnvS3dNode target_node;
    LnvS3dAnimPath path;
    LnvS3dAnimInterp interpolation;
    float *times_sec;
    float *values;
    uint32_t keyframe_count;
    uint32_t morph_count;
    uint32_t components;
} LnvS3dAnimChannel_;

typedef struct LnvS3dClip_ {
    char *name;
    size_t name_bytes;
    LnvS3dAnimChannel_ *channels;
    uint32_t channel_count;
    double duration_sec;

    /* Playback state */
    bool playing;
    LnvAnimClock clock;
    LnvAnimDirection direction;
    LnvAnimFillMode fill_mode;
    float speed;
    float weight;
    bool loop;
    double elapsed_sec;
    int64_t last_clock_ns;
    bool has_clock_base;
    bool shown;       /* applied since it was played: with nothing left to run it only holds its last values */
} LnvS3dClip_;

typedef struct LnvS3dAsset_ {
    LnvS3dNode root_node;
    LnvS3dNode *nodes;
    uint32_t node_count;
    LnvS3dSkin *skins;
    uint32_t skin_count;
    LnvS3dClip *clips;
    uint32_t clip_count;
    LnvR3dMaterial *materials;
    uint32_t material_count;
    LnvR3dMesh *meshes;
    uint32_t mesh_count;
    LnvGpuTexture *textures;
    uint32_t texture_count;
    LnvGpuSampler *samplers;
    uint32_t sampler_count;
} LnvS3dAsset_;

struct LnvScene3D {
    LnvRender3D *r3d;
    LnvContext *ctx;
    const LnvAllocator *allocator;
    uint32_t max_nodes;

    LnvHandleTable nodes;  /* LnvS3dNode_, tag 0xA1 */
    LnvHandleTable skins;  /* LnvS3dSkin_, tag 0xA2 */
    LnvHandleTable clips;  /* LnvS3dClip_, tag 0xA3 */
    LnvHandleTable assets; /* LnvS3dAsset_, tag 0xA4 */

    /* Topology-sorted update buckets & scratch buffers (steady-state zero heap allocation). */
    LnvVec depth_lists[LNV_S3D_MAX_HIERARCHY_DEPTH + 1u]; /* uint64_t node handles per depth */
    LnvVec dirty_nodes;                                   /* uint64_t node handles */
    LnvVec submit_joint_mats;                             /* LnvMat4 scratch for skinned submission */
    LnvVec anim_touched_nodes;                            /* uint64_t node handles touched by clips */
    LnvWatch_ *watching;  /* the views to be told when their picture is no longer right (RFC-0024 section 5.4) */
    LnvWatch_ r3d_watch;  /* in the list of `r3d` */

    bool any_dirty;
    uint64_t dirty_visits_for_test;
};

/* Internal helpers shared across scene3d.c and s3d_anim.c */
LnvResult lnv_s3d_check_thread_(const LnvScene3D *scene);
void lnv_s3d_mark_dirty_subtree_(LnvScene3D *scene, LnvS3dNode_ *n);
LnvResult lnv_s3d_flush_transforms_(LnvScene3D *scene);
LnvMat4 lnv_s3d_trs_to_mat4_(const LnvS3dTransform *trs);
bool lnv_s3d_vec3_is_finite_(LnvVec3 v);
bool lnv_s3d_quat_is_finite_(LnvQuat q);
LnvQuat lnv_s3d_quat_normalize_safe_(LnvQuat q);

/* For Ext::Viewport3D: `watch` is told of changes until lnv_watch_remove_, or until the scene is gone. */
void lnv_s3d_watch_(LnvScene3D *scene, LnvWatch_ *watch);
/* The camera of a node, seen from where the node is; the default one if it has none. LNV_ERR_STALE_HANDLE: the node is gone. */
LnvResult lnv_s3d_camera_(LnvScene3D *scene, LnvS3dNode camera_node, LnvR3dCamera *out_camera);

void lnv_s3d_clip_free_payload_(LnvScene3D *scene, LnvS3dClip_ *c);
LnvResult lnv_s3d_apply_playing_clips_(LnvScene3D *scene, double dt_sec, bool use_clock,
                                       LnvAnimClock clock, int64_t time_ns);

#endif /* LUNIVECT_SCENE3D_INTERNAL_H */
