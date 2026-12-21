/*
 * Lunivect Ext::ModelImport - internal shared types, sandboxed FS, limits, and rollback tracker.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXT_MODEL_IMPORT_INTERNAL_H
#define LUNIVECT_EXT_MODEL_IMPORT_INTERNAL_H

#include "lunivect/ext/model_import.h"
#include "lunivect/core/containers.h"
#include "lunivect/core/fs.h"
#include "lunivect/core/math.h"
#include "lunivect/core/memory.h"
#include "lunivect/core/text.h"

#if defined(LNV_MODEL_IMPORT_HAS_IMAGE)
#  include "lunivect/image.h"
#endif

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Internal Scene3D accessors (defined in src/scene3d/scene3d.c, not exported). */
LnvRender3D *lnv_s3d_get_r3d_(const LnvScene3D *scene);
LnvContext *lnv_s3d_get_context_(const LnvScene3D *scene);
const LnvAllocator *lnv_s3d_get_allocator_(const LnvScene3D *scene);
LnvResult lnv_s3d_asset_create_(
    LnvScene3D *scene,
    LnvS3dNode root_node,
    const LnvS3dNode *nodes, uint32_t node_count,
    const LnvS3dSkin *skins, uint32_t skin_count,
    const LnvS3dClip *clips, uint32_t clip_count,
    const LnvR3dMaterial *materials, uint32_t material_count,
    const LnvR3dMesh *meshes, uint32_t mesh_count,
    const LnvGpuTexture *textures, uint32_t texture_count,
    const LnvGpuSampler *samplers, uint32_t sampler_count,
    LnvS3dAsset *out_asset);

/* ADR-0022 §5.1 hard limits. */
#define LNV_MI_DEF_FILE_BYTES_      (64ULL * 1024ULL * 1024ULL)
#define LNV_MI_MAX_FILE_BYTES_      (256ULL * 1024ULL * 1024ULL)
#define LNV_MI_MAX_JSON_BYTES_      (32ULL * 1024ULL * 1024ULL)
#define LNV_MI_DEF_MEM_BUDGET_      (256ULL * 1024ULL * 1024ULL)
#define LNV_MI_MAX_MEM_BUDGET_      (512ULL * 1024ULL * 1024ULL)
#define LNV_MI_DEF_EXT_BYTES_       (128ULL * 1024ULL * 1024ULL)
#define LNV_MI_MAX_EXT_BYTES_       (256ULL * 1024ULL * 1024ULL)
#define LNV_MI_DEF_VERTICES_        4000000u
#define LNV_MI_MAX_VERTICES_        8000000u
#define LNV_MI_DEF_INDICES_         12000000u
#define LNV_MI_MAX_INDICES_         24000000u
#define LNV_MI_MAX_NODES_           65536u
#define LNV_MI_MAX_DEPTH_           128u
#define LNV_MI_MAX_MESHES_          16384u
#define LNV_MI_MAX_PRIMITIVES_      1024u
#define LNV_MI_MAX_MATERIALS_       4096u
#define LNV_MI_MAX_TEXTURES_        4096u
#define LNV_MI_MAX_SKINS_           1024u
#define LNV_MI_MAX_JOINTS_          256u
#define LNV_MI_MAX_CLIPS_           1024u
#define LNV_MI_MAX_CHANNELS_        16384u
#define LNV_MI_MAX_ANIM_KEYFRAMES_  2000000u
#define LNV_MI_MAX_ANIM_FLOATS_     8000000u
#define LNV_MI_MAX_MORPHS_          8u
#define LNV_MI_OBJ_MAX_LINE_BYTES_  65536u
#define LNV_MI_OBJ_MAX_FACE_VERTS_  256u
#define LNV_MI_OBJ_MAX_LINES_       4000000u
#define LNV_MI_OBJ_MAX_MTLLIBS_     16u

typedef struct LnvMiResolvedOpts_ {
    bool allow_external_files;
    bool decode_textures;
    bool generate_missing_normals;
    bool generate_missing_tangents;
    bool retain_mesh_cpu_copy;
    LnvS3dNode parent_node;
    uint64_t max_file_bytes;
    uint64_t max_memory_budget_bytes;
    uint32_t max_vertices;
    uint32_t max_indices;
    uint32_t max_nodes;
    uint32_t max_depth;
    uint32_t max_meshes;
    uint32_t max_materials;
    uint32_t max_textures;
} LnvMiResolvedOpts_;

typedef struct LnvMiTracker_ {
    LnvScene3D *scene;
    LnvRender3D *r3d;
    LnvGpuDevice *dev;
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvMiResolvedOpts_ opts;

    LnvS3dNode root_node;
    LnvVec nodes;     /* LnvS3dNode */
    LnvVec skins;     /* LnvS3dSkin */
    LnvVec clips;     /* LnvS3dClip */
    LnvVec materials; /* LnvR3dMaterial */
    LnvVec meshes;    /* LnvR3dMesh */
    LnvVec textures;  /* LnvGpuTexture */
    LnvVec samplers;  /* LnvGpuSampler */

    uint64_t cpu_alloc_bytes;
    uint64_t ext_read_bytes;
    uint32_t vertices_total;
    uint32_t triangles_total;
    uint32_t textures_skipped_no_image;
} LnvMiTracker_;

typedef struct LnvMiBudget_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    uint64_t live_bytes;
    uint64_t budget_bytes;
    uint64_t ext_read_bytes;
    uint64_t ext_budget_bytes;
    bool exceeded;
} LnvMiBudget_;

void lnv_mi_budget_init_(LnvMiBudget_ *b, const LnvAllocator *inner,
                         uint64_t budget_bytes, uint64_t ext_budget_bytes);

LNV_INLINE LnvResult lnv_mi_budget_oom_err_(const LnvMiBudget_ *b)
{
    return (b != NULL && b->exceeded) ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
}

LNV_INLINE LnvResult lnv_mi_check_thread_(const LnvScene3D *scene)
{
    const LnvContext *ctx = lnv_s3d_get_context_(scene);
    if (ctx == NULL) return LNV_OK;
    return lnv_context_check_thread(ctx);
}

LnvResult lnv_mi_extract_base_dir_(const char *path, char *out_buf, size_t out_cap);
LnvResult lnv_mi_resolve_opts_(const LnvModelImportOptions *in_opts, LnvMiResolvedOpts_ *out_opts);
void lnv_mi_write_stats_(const LnvMiTracker_ *tr, LnvModelImportStats *out_stats);
LnvResult lnv_mi_tracker_init_(LnvMiTracker_ *tr, LnvScene3D *scene, const LnvMiResolvedOpts_ *opts);
void lnv_mi_tracker_rollback_(LnvMiTracker_ *tr);
void lnv_mi_tracker_free_arrays_(LnvMiTracker_ *tr);
LnvResult lnv_mi_tracker_finalize_(LnvMiTracker_ *tr, LnvS3dAsset *out_asset, LnvModelImportStats *out_stats);

LnvResult lnv_mi_push_node_(LnvMiTracker_ *tr, LnvS3dNode h);
LnvResult lnv_mi_push_skin_(LnvMiTracker_ *tr, LnvS3dSkin h);
LnvResult lnv_mi_push_clip_(LnvMiTracker_ *tr, LnvS3dClip h);
LnvResult lnv_mi_push_material_(LnvMiTracker_ *tr, LnvR3dMaterial h);
LnvResult lnv_mi_push_mesh_(LnvMiTracker_ *tr, LnvR3dMesh h);
LnvResult lnv_mi_push_texture_(LnvMiTracker_ *tr, LnvGpuTexture h);
LnvResult lnv_mi_push_sampler_(LnvMiTracker_ *tr, LnvGpuSampler h);

LnvResult lnv_mi_sanitize_rel_path_(const char *base_dir, const char *rel_path, char *out_buf, size_t out_cap);
LnvResult lnv_mi_sanitize_uri_path_(const char *base_dir, const char *uri, char *out_buf, size_t out_cap);
LnvResult lnv_mi_read_sandbox_file_(const LnvFileSystem *fs, const char *path, uint64_t max_bytes,
                                    const LnvAllocator *alloc, void **out_data, size_t *out_size);
LnvResult lnv_mi_upload_image_bytes_(LnvMiTracker_ *tr, const void *encoded_bytes, size_t byte_len,
                                     bool srgb, LnvGpuTexture *out_tex);
void lnv_mi_compute_flat_normals_(const LnvVec3 *pos, uint32_t vcount, const uint32_t *idx, uint32_t icount,
                                  LnvVec3 *out_normals);
LnvResult lnv_mi_compute_tangents_(const LnvVec3 *pos, const LnvVec3 *nrm, const LnvVec2 *uv0,
                                   uint32_t vcount, uint32_t v_base,
                                   const uint32_t *idx, uint32_t icount,
                                   LnvVec4 *out_tangents, const LnvAllocator *alloc);

/* Headless CPU-only validation entry points for libFuzzer targets. */
LnvResult lnv_mi_fuzz_validate_gltf_(const void *data, size_t byte_len);
LnvResult lnv_mi_fuzz_validate_gltf_fs_(const void *data, size_t byte_len,
                                        const LnvFileSystem *external_fs, const char *base_dir,
                                        const LnvAllocator *alloc);
LnvResult lnv_mi_fuzz_validate_obj_(const void *data, size_t byte_len);
LnvResult lnv_mi_fuzz_validate_obj_fs_(const void *data, size_t byte_len,
                                       const LnvFileSystem *external_fs, const char *base_dir,
                                       const LnvAllocator *alloc);

#ifdef __cplusplus
}
#endif

#endif /* LUNIVECT_EXT_MODEL_IMPORT_INTERNAL_H */
