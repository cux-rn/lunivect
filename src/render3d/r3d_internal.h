/*
 * Lunivect Render3D - internal declarations shared across src/render3d translation units.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER3D_INTERNAL_H
#define LUNIVECT_RENDER3D_INTERNAL_H

#include "lunivect/render3d.h"
#include "lunivect/core/containers.h"
#include "lunivect/core/memory.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/time.h"

#include "../core/watch.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LNV_R3D_MAX_VERTICES_HARD     8000000u
#define LNV_R3D_MAX_INDICES_HARD      24000000u
#define LNV_R3D_MAX_SUBMESHES_HARD    1024u
#define LNV_R3D_MAX_DRAW_ITEMS_HARD   262144u
#define LNV_R3D_DEFAULT_MAX_DRAWS     65536u
#define LNV_R3D_INST_BATCH_MAX        128u /* 128 * 80 B = 10,240 B <= 16,384 B GLES3 UBO ceiling */
#define LNV_R3D_STANDARD_Z_FAR_CLAMP  10000.0f
#define LNV_R3D_PI_F                  3.14159265358979323846f
#define LNV_R3D_IBL_PREFILTER_MIPS    5u
#define LNV_R3D_IBL_IRRADIANCE_SIZE   32u
#define LNV_R3D_BRDF_LUT_SIZE         128u
#define LNV_R3D_DEFAULT_SHADOW_SIZE   2048u
#define LNV_R3D_PART_CPU_BATCH_MAX    256u /* 256 * 32 B = 8,192 B <= 16,384 B GLES3 UBO ceiling */

/* Packed interleaved vertex layout (60 bytes, 5 attributes: locations 0..4). */
typedef struct LnvR3dVertex_ {
    float pos[3];     /* location 0: FLOAT3 */
    float normal[3];  /* location 1: FLOAT3 */
    float tangent[4]; /* location 2: FLOAT4 (xyz + w handedness) */
    float uv01[4];    /* location 3: FLOAT4 (xy = uv0, zw = uv1) */
    uint8_t color[4]; /* location 4: UNORM8X4 */
} LnvR3dVertex_;

/* Optional secondary skin/morph vertex stream (24 bytes, buffer slot 1, locations 5..7). */
typedef struct LnvR3dSkinVertex_ {
    uint8_t joints[4]; /* location 5 (or 1 in shadow): UINT8X4 (0..255) */
    float weights[4];  /* location 6 (or 2 in shadow): FLOAT4 */
    uint32_t vertex_id;/* location 7 (or 3 in shadow): UINT32 (exact mesh vertex index) */
} LnvR3dSkinVertex_;

typedef struct LnvR3dSkinUbo_ {
    float skin_rows[LNV_R3D_MAX_JOINTS * 12u]; /* 256 * 3 * float4 = 12,288 B */
} LnvR3dSkinUbo_;

typedef struct LnvR3dMorphUbo_ {
    float morph_w0[4];
    float morph_w1[4];
    float morph_info0[4]; /* x = morph_count, y = vertex_count, z = tex_width, w = 0 */
    float morph_info1[4]; /* x = has_skin (0/1), y = joint_count, zw = 0 */
} LnvR3dMorphUbo_;

/* GPU uniform buffer layouts (must match src/render3d/shaders/r3d_core.hlsl). */
typedef struct LnvR3dFrameUbo_ {
    float view_proj_col[16];
    float camera_pos_time[4];
    float ambient_sky[4];
    float ambient_ground[4];
    float fog_params0[4];
    float fog_params1[4];
} LnvR3dFrameUbo_;

typedef struct LnvR3dLightUbo_ {
    float lights[256 * 4]; /* 64 lights * 4 float4s = 4,096 B */
} LnvR3dLightUbo_;

typedef struct LnvR3dShadowUbo_ {
    float csm_vp_col[16 * 4];
    float csm_splits[4];
    float csm_params0[4];
    float csm_params1[4];
    float csm_cam_fwd[4];
} LnvR3dShadowUbo_;

typedef struct LnvR3dShadowPassUbo_ {
    float shadow_vp_col[16];
} LnvR3dShadowPassUbo_;

typedef struct LnvR3dIblParamsUbo_ {
    float ibl_p0[4];
    float ibl_sun[4];
    float ibl_zenith[4];
    float ibl_horizon[4];
    float ibl_ground[4];
} LnvR3dIblParamsUbo_;

typedef struct LnvR3dSkyboxUbo_ {
    float sky_fwd[4];
    float sky_right[4];
    float sky_up[4];
} LnvR3dSkyboxUbo_;

typedef struct LnvR3dMaterialUbo_ {
    float base_color[4];
    float mr_params[4];
    float emissive_alpha[4];
    float flags[4];
    float uv_select0[4];
    float uv_select1[4];
    float uv_xform[10 * 4]; /* 5 slots * 2 float4s */
} LnvR3dMaterialUbo_;

typedef struct LnvR3dInstanceGpu_ {
    float world_col[16];
    float tint[4];
} LnvR3dInstanceGpu_;

typedef struct LnvR3dInstanceUbo_ {
    LnvR3dInstanceGpu_ inst[LNV_R3D_INST_BATCH_MAX];
} LnvR3dInstanceUbo_;

typedef struct LnvR3dPostUbo_ {
    float post0[4];
    float post1[4];
    float post_tint[4];
    float post_uv[4];
} LnvR3dPostUbo_;

typedef struct LnvR3dPpUbo_ {
    float pp_p0[4];
    float pp_uv[4];
} LnvR3dPpUbo_;

#define LNV_R3D_PART_MAX_SPAWN_BATCHES 8u

typedef struct LnvR3dPartSpawnBatch_ {
    uint32_t count;
    float    dt_after;
} LnvR3dPartSpawnBatch_;

typedef struct LnvR3dPartStepUbo_ {
    float pstep0[4];
    float pstep1[4];
    float pstep2[4];     /* x = size_end, y = spawn_batch_count */
    float pgravity[4];
    float pvel_min[4];
    float pvel_max[4];
    float pcol_start[4];
    float pcol_end[4];
    float pbatch_end[8]; /* cumulative spawn end offsets for up to 8 batches */
    float pbatch_dt[8];  /* dt_after integrated for each spawn batch */
} LnvR3dPartStepUbo_;

typedef struct LnvR3dPartDrawUbo_ {
    float view_proj[16];
    float world[16];
    float cam_right[4];
    float cam_up[4];
    float flags[4];
} LnvR3dPartDrawUbo_;

typedef struct LnvR3dPartBatchUbo_ {
    float pos_size[LNV_R3D_PART_CPU_BATCH_MAX * 4u];
    float color[LNV_R3D_PART_CPU_BATCH_MAX * 4u];
} LnvR3dPartBatchUbo_;

/* 64-byte particle record matching cs_particle_step / vs_particle_gpu. */
typedef struct LnvR3dParticleRec_ {
    float pos_age[4];
    float vel_life[4];
    float color[4];
    float size_seed[4];
} LnvR3dParticleRec_;

/* Particle system payload in LnvHandleTable (tag 0x95). */
typedef struct LnvR3dParticleSystem_ {
    LnvR3dParticleDesc desc;
    bool use_gpu_compute;
    LnvGpuBuffer gpu_buf;           /* STORAGE | COPY_DST when use_gpu_compute */
    LnvR3dParticleRec_ *cpu_recs;   /* allocated once when !use_gpu_compute */
    size_t cpu_recs_bytes;
    uint32_t spawn_cursor;
    uint32_t rng_state;
    float emit_accum;
    float pending_dt;
    uint32_t pending_spawn;
    uint32_t cpu_spawned_this_frame;
    LnvR3dPartSpawnBatch_ spawn_batches[LNV_R3D_PART_MAX_SPAWN_BATCHES];
    uint32_t spawn_batch_count;
    bool cpu_spawn_seeded;          /* true once CPU rng_state advanced for this frame's spawns */
    bool gpu_needs_clear;
    char debug_name[LNV_GPU_DEBUG_NAME_MAX];
} LnvR3dParticleSystem_;

typedef struct LnvR3dPartDrawItem_ {
    uint64_t ps_id;
    LnvMat4 world;
} LnvR3dPartDrawItem_;

typedef struct LnvR3dPartPipeKey_ {
    LnvGpuFormat color_format;
    LnvGpuFormat depth_format;
    uint32_t sample_count;
    uint32_t reverse_z;
    LnvR3dParticleBlend blend;
    uint32_t use_gpu_buf; /* 0 = CPU UBO batch VS, 1 = GPU storage buffer VS */
} LnvR3dPartPipeKey_;

typedef struct LnvR3dPartPipeEntry_ {
    LnvR3dPartPipeKey_ key;
    LnvGpuPipeline pipe;
} LnvR3dPartPipeEntry_;

typedef struct LnvR3dAaPipeKey_ {
    LnvGpuFormat color_format;
    uint32_t alpha_blend;
} LnvR3dAaPipeKey_;

typedef struct LnvR3dAaPipeEntry_ {
    LnvR3dAaPipeKey_ key;
    LnvGpuPipeline pipe;
} LnvR3dAaPipeEntry_;

/* Frustum: 6 normalized inward-facing planes (ax + by + cz + d >= 0 is inside). */
typedef struct LnvR3dFrustum_ {
    float planes[6][4];
} LnvR3dFrustum_;

/* Mesh payload in LnvHandleTable (tag 0x91). */
typedef struct LnvR3dMesh_ {
    LnvGpuBuffer vb;
    LnvGpuBuffer ib;
    LnvGpuBuffer skin_vb;   /* allocated iff has_skin || morph_target_count > 0 */
    LnvGpuBuffer morph_buf; /* ByteAddressBuffer when gpu_morph_storage && morph_target_count > 0 */
    LnvGpuTexture morph_tex;/* 2D RGBA32_FLOAT texture when !gpu_morph_storage && morph_target_count > 0 */
    uint32_t morph_tex_width;
    uint32_t morph_tex_height;
    uint32_t morph_target_count;
    bool has_skin;
    LnvR3dIndexFormat index_format;
    uint32_t vertex_count;
    uint32_t index_count;
    LnvR3dSubmesh *submeshes;
    uint32_t submesh_count;
    LnvR3dBounds bounds;
    LnvR3dMeshFlags flags;
    uint64_t gpu_generation;
    bool rebased_indices; /* true when vertex_offset was folded into indices on !DRAW_BASE_VERTEX */
    /* Optional CPU shadow copy when LNV_R3D_MESH_RETAIN_CPU_COPY is set (RFC-0024 OQ-4). */
    LnvR3dVertex_ *cpu_vertices;
    size_t cpu_vertices_bytes;
    void *cpu_indices;
    size_t cpu_indices_bytes;
    LnvR3dSkinVertex_ *cpu_skin_verts;
    size_t cpu_skin_bytes;
    float *cpu_morph_floats;
    size_t cpu_morph_bytes;
    char debug_name[LNV_GPU_DEBUG_NAME_MAX];
} LnvR3dMesh_;

typedef struct LnvR3dShader_ {
    LnvR3dShaderMode mode;
    uint32_t uniform_size;
    LnvGpuShader frag_shader;
    char debug_name[LNV_GPU_DEBUG_NAME_MAX];
} LnvR3dShader_;

typedef struct LnvR3dCustomMatUbo_ {
    float flags[4]; /* alpha_mode, alpha_cutoff, receive_shadows, double_sided */
} LnvR3dCustomMatUbo_;

/* Material payload in LnvHandleTable (tag 0x92). */
typedef struct LnvR3dMaterial_ {
    LnvR3dMaterialKind kind;
    LnvR3dAlphaMode alpha_mode;
    bool double_sided;
    bool cast_shadows;
    bool receive_shadows;
    LnvGpuTexture textures[5]; /* 0=base, 1=mr, 2=normal, 3=occ, 4=emissive (borrowed) */
    LnvGpuSampler samplers[5]; /* borrowed */
    LnvR3dMaterialUbo_ ubo;
    uint64_t custom_shader_id;
    uint32_t custom_uniform_size;
    uint8_t custom_uniforms[LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE];
    char debug_name[LNV_GPU_DEBUG_NAME_MAX];
} LnvR3dMaterial_;

/* Environment IBL payload in LnvHandleTable (tag 0x93). */
typedef struct LnvR3dEnv_ {
    LnvGpuTexture radiance_cube;   /* 6-face HDR/SDR skybox + source radiance */
    LnvGpuTexture irradiance_cube; /* 32x32 6-face diffuse irradiance */
    LnvGpuTexture prefilter_cube;  /* mipmapped GGX specular prefilter */
    uint32_t cubemap_size;
    uint32_t prefilter_size;
    uint32_t prefilter_mips;
    bool is_procedural_sky;
    LnvR3dProceduralSkyDesc sky_desc;
    char debug_name[LNV_GPU_DEBUG_NAME_MAX];
} LnvR3dEnv_;

typedef struct LnvR3dShadowPipeKey_ {
    LnvGpuTopology topology;
    uint32_t double_sided;
    LnvGpuFormat depth_format;
    uint32_t skinned; /* 0 = static/instanced, 1 = skinned/morphed */
} LnvR3dShadowPipeKey_;

typedef struct LnvR3dShadowPipeEntry_ {
    LnvR3dShadowPipeKey_ key;
    LnvGpuPipeline pipe;
} LnvR3dShadowPipeEntry_;

typedef struct LnvR3dSkyboxPipeKey_ {
    LnvGpuFormat color_format;
    LnvGpuFormat depth_format;
    uint32_t sample_count;
    uint32_t reverse_z;
} LnvR3dSkyboxPipeKey_;

typedef struct LnvR3dSkyboxPipeEntry_ {
    LnvR3dSkyboxPipeKey_ key;
    LnvGpuPipeline pipe;
} LnvR3dSkyboxPipeEntry_;

/* Cached graphics pipeline entry. */
typedef struct LnvR3dPipeKey_ {
    LnvGpuTopology topology;
    LnvR3dAlphaMode alpha_mode;
    uint32_t double_sided;
    uint32_t sample_count;
    LnvGpuFormat color_format;
    LnvGpuFormat depth_format;
    uint32_t reverse_z;
    uint32_t skinned; /* 0 = static/instanced, 1 = skinned/morphed */
    uint64_t custom_shader_id; /* 0 = built-in ps_pbr */
} LnvR3dPipeKey_;

typedef struct LnvR3dPipeEntry_ {
    LnvR3dPipeKey_ key;
    LnvGpuPipeline pipe;
} LnvR3dPipeEntry_;

typedef struct LnvR3dPostPipeKey_ {
    LnvGpuFormat color_format;
    uint32_t alpha_blend; /* 0 = opaque replace, 1 = alpha-over (LOAD mode) */
} LnvR3dPostPipeKey_;

typedef struct LnvR3dPostPipeEntry_ {
    LnvR3dPostPipeKey_ key;
    LnvGpuPipeline pipe;
} LnvR3dPostPipeEntry_;

/* Per-skinned-draw payload stored in frame->skin_draws (steady-state reusable). */
typedef struct LnvR3dSkinDraw_ {
    uint32_t joint_offset; /* offset in floats inside frame->skin_joints (12 floats/joint) */
    uint32_t joint_count;
    float morph_weights[LNV_R3D_MAX_MORPH_TARGETS];
    uint32_t morph_count;
} LnvR3dSkinDraw_;

/* Per-instance CPU metadata parallel to frame->instances (not uploaded to GPU). */
typedef struct LnvR3dInstMeta_ {
    LnvR3dBounds world_bounds;
    uint8_t in_camera;
} LnvR3dInstMeta_;

/* Recorded draw item inside LnvR3dFrame (steady-state reusable array). */
typedef struct LnvR3dDrawItem_ {
    uint64_t mesh_id;
    uint64_t mat_id;
    uint32_t submesh_index;
    uint32_t inst_offset; /* index into frame->instances / frame->inst_meta */
    uint32_t inst_count;
    int32_t skin_index;   /* -1 = static/instanced, >= 0 = index into frame->skin_draws */
    float view_depth;     /* camera-space distance along -Z for front-to-back / back-to-front sorting */
    uint8_t is_blend;
    uint8_t in_camera_any;
} LnvR3dDrawItem_;

struct LnvR3dFrame {
    LnvRender3D *r3d;
    bool active;
    LnvResult sticky_error;
    LnvR3dTarget target;
    LnvR3dCamera camera;
    uint32_t target_w;
    uint32_t target_h;
    LnvGpuFormat target_format;
    bool target_encode;       /* the shader applies the curve of sRGB: not an _SRGB format, nor half floats that hold linear light */
    LnvColor clear_stored;    /* the clear colour as the target holds it */
    uint32_t vp_x;
    uint32_t vp_y;
    uint32_t vp_w;
    uint32_t vp_h;
    uint32_t msaa_samples;
    LnvMat4 view_proj;
    LnvVec3 camera_world_pos;
    LnvVec3 camera_forward;
    LnvR3dFrustum_ frustum;
    LnvR3dLight lights[LNV_R3D_MAX_FORWARD_LIGHTS];
    uint32_t light_count;
    LnvVec items;       /* LnvR3dDrawItem_ */
    LnvVec instances;   /* LnvR3dInstanceGpu_ */
    LnvVec inst_meta;   /* LnvR3dInstMeta_ (parallel to instances) */
    LnvVec order;       /* uint32_t indices into items */
    LnvVec skin_draws;     /* LnvR3dSkinDraw_ */
    LnvVec skin_joints;    /* float (12 floats per joint: 3x4 affine rows) */
    LnvVec particle_draws; /* LnvR3dPartDrawItem_ */
    uint32_t culled_count;
    uint32_t camera_item_count;
    uint32_t shadow_only_item_count;
    bool shadow_only_limit_logged;
};

/* The textures of one size and one number of samples; all zero: none. */
typedef struct LnvR3dTargets_ {
    uint32_t w;
    uint32_t h;
    uint32_t msaa;
    int64_t used_ns;              /* lnv_time_now_ns of the last frame that was made in it */
    uint64_t stamp;               /* and which one that was: LnvRender3D::frames */
    LnvGpuTexture hdr_color;      /* 1x resolved HDR/SDR color texture (SAMPLED | RENDER_TARGET) */
    LnvGpuTexture hdr_msaa_color; /* MSAA color attachment when msaa > 1 */
    LnvGpuTexture depth_tex;      /* depth attachment matching msaa */
    uint32_t bloom_w;             /* half of w and h; 0: no frame with bloom yet */
    uint32_t bloom_h;
    LnvGpuTexture bloom_a;        /* half-res HDR bloom extract / final blurred result */
    LnvGpuTexture bloom_b;        /* half-res HDR bloom horizontal blur ping-pong */
    LnvGpuTexture aa_ldr;         /* full-res RGBA8_UNORM pre-AA tone-mapped buffer; {0}: no frame with anti-aliasing yet */
} LnvR3dTargets_;

#define LNV_R3D_PARKED_TARGETS_ 2u
#define LNV_R3D_TARGETS_KEPT_NS_ 2000000000ll

struct LnvRender3D {
    LnvGpuDevice *device;
    LnvContext *ctx;
    const LnvAllocator *allocator;
    LnvGpuCaps gpu_caps;
    LnvR3dCaps caps;
    uint32_t msaa_missing;        /* numbers of samples (2 | 4 | 8) below caps.max_msaa_samples that the device has turned down */
    LnvR3dDesc desc;
    LnvR3dStats last_stats;
    uint64_t gpu_generation;
    uint32_t max_draw_items;

    /* Handle tables */
    LnvHandleTable meshes;    /* LnvR3dMesh_, tag 0x91 */
    LnvHandleTable materials; /* LnvR3dMaterial_, tag 0x92 */
    LnvHandleTable envs;      /* LnvR3dEnv_, tag 0x93 */
    LnvHandleTable shaders;   /* LnvR3dShader_, tag 0x94 */
    LnvHandleTable particles; /* LnvR3dParticleSystem_, tag 0x95 */

    /* Built-in shaders & defaults */
    LnvGpuShader vs_main;
    LnvGpuShader ps_pbr;
    LnvGpuShader vs_shadow;
    LnvGpuShader vs_skinned;
    LnvGpuShader vs_shadow_skinned;
    LnvGpuShader vs_fullscreen;
    LnvGpuShader ps_tonemap;
    LnvGpuShader vs_ibl_quad;
    LnvGpuShader ps_brdf_lut;
    LnvGpuShader ps_equirect_to_cube;
    LnvGpuShader ps_cube_copy;
    LnvGpuShader ps_procedural_sky;
    LnvGpuShader ps_irradiance;
    LnvGpuShader ps_prefilter;
    LnvGpuShader vs_skybox;
    LnvGpuShader ps_skybox;
    LnvGpuShader vs_pp_tri;
    LnvGpuShader ps_bloom_extract;
    LnvGpuShader ps_bloom_blur;
    LnvGpuShader ps_aa;
    LnvGpuShader cs_particle_step;
    LnvGpuShader vs_particle_cpu;
    LnvGpuShader vs_particle_gpu;
    LnvGpuShader ps_particle;

    LnvGpuTexture default_white;
    LnvGpuTexture default_normal;
    LnvGpuTexture default_black;
    LnvGpuTexture default_cube_black;
    LnvGpuBuffer default_morph_buf;  /* 16 B zeroed STORAGE buffer bound when morph_count==0 on storage path */
    LnvGpuTexture default_morph_tex; /* 1x1 RGBA32_FLOAT zeroed texture bound when morph_count==0 on tex path */
    LnvGpuTexture brdf_lut;
    LnvGpuFormat brdf_lut_format;
    bool brdf_lut_dirty;
    LnvGpuSampler default_sampler;
    LnvGpuSampler clamp_sampler;
    LnvGpuSampler ibl_sampler;
    LnvGpuSampler csm_cmp_sampler;

    /* Shadow map resources */
    LnvGpuFormat shadow_depth_format;
    uint32_t shadow_map_size;
    uint32_t csm_tile_size;        /* per-cascade resolution (== shadow_map_size or clamped 2D atlas tile) */
    LnvGpuTexture csm_dummy;       /* 4x4x1 depth array bound when 2D_ARRAY CSM is inactive */
    LnvGpuTexture csm_atlas_dummy; /* 4x4 2D depth texture bound when 2D atlas CSM is inactive */
    bool csm_dummy_dirty;
    LnvGpuTexture csm_depth;       /* 2D_ARRAY (size x size x cascades) or 2D 2x2 atlas ((tile*2) x (tile*2)) */
    uint32_t csm_cascades;
    uint64_t csm_stamp;            /* the last frame with shadows; goes with the set of that one */

    /* Cached IBL baking pipelines */
    LnvGpuPipeline pipe_brdf_lut;
    LnvGpuPipeline pipe_equirect_to_cube;
    LnvGpuPipeline pipe_cube_copy;
    LnvGpuPipeline pipe_procedural_sky;
    LnvGpuPipeline pipe_irradiance;
    LnvGpuPipeline pipe_prefilter;
    LnvGpuPipeline pipe_bloom_extract;
    LnvGpuPipeline pipe_bloom_blur;
    LnvGpuComputePipeline pipe_part_step;

    /* What a picture is made in before it is tone-mapped into the target. `rt` is the set of the last frame. Two more are kept for the
     * other sizes that are drawn in turn (several views); see lnv_r3d_ensure_targets_ for how long. */
    uint64_t frames;
    LnvR3dTargets_ rt;
    LnvR3dTargets_ parked[LNV_R3D_PARKED_TARGETS_];

    LnvWatch_ *watching; /* the scenes to be told when a mesh, a material or an environment changes (RFC-0024 section 5.4) */

    /* Pipeline caches */
    LnvVec pbr_pipes;    /* LnvR3dPipeEntry_ */
    LnvVec post_pipes;   /* LnvR3dPostPipeEntry_ */
    LnvVec shadow_pipes; /* LnvR3dShadowPipeEntry_ */
    LnvVec skybox_pipes; /* LnvR3dSkyboxPipeEntry_ */
    LnvVec aa_pipes;     /* LnvR3dAaPipeEntry_ */
    LnvVec part_pipes;   /* LnvR3dPartPipeEntry_ */

    /* Single embedded reusable frame (steady-state zero heap allocation) */
    struct LnvR3dFrame frame;
};

/* ---- Internal math helpers (r3d_math.c) ------------------------------------------------------ */
bool lnv_r3d_mat4_is_finite_(const LnvMat4 *m);
bool lnv_r3d_vec3_is_finite_(LnvVec3 v);
LnvMat4 lnv_r3d_proj_matrix_(const LnvR3dCamera *cam, float aspect, bool reverse_z);
void lnv_r3d_extract_frustum_(const LnvMat4 *vp, bool reverse_z, LnvR3dFrustum_ *out);
LnvR3dBounds lnv_r3d_transform_bounds_(LnvR3dBounds local, const LnvMat4 *world);
bool lnv_r3d_frustum_intersects_bounds_(const LnvR3dFrustum_ *frustum, LnvR3dBounds b);
LnvVec3 lnv_r3d_camera_pos_from_view_(const LnvMat4 *view);
LnvVec3 lnv_r3d_camera_forward_from_view_(const LnvMat4 *view);
void lnv_r3d_pack_skin_joints_3x4_(const LnvMat4 *joints, uint32_t count, float *out_floats);

/* ---- Internal core helpers (r3d_core.c) ------------------------------------------------------ */
LnvResult lnv_r3d_ensure_targets_(LnvRender3D *r3d, uint32_t w, uint32_t h, uint32_t msaa);
/* For Ext::Viewport3D. Which frame was the last; and that this one is over and done with for whoever has drawn it: what it was made in goes,
 * unless somebody has drawn in the same set since, and so do sets that nobody has used for two seconds. `stamp` 0: only these. */
uint64_t lnv_r3d_last_stamp_(const LnvRender3D *r3d);
void lnv_r3d_release_targets_(LnvRender3D *r3d, uint64_t stamp);
/* What `msaa_samples` of a target comes to: what the device has; if not that number, the next one up, else the next one down. */
uint32_t lnv_r3d_pick_msaa_(const LnvRender3D *r3d, uint32_t req);
/* For Scene3D: `watch` is told of changes until lnv_watch_remove_, or until `r3d` is gone. */
void lnv_r3d_watch_(LnvRender3D *r3d, LnvWatch_ *watch);
LnvResult lnv_r3d_get_pbr_pipeline_(LnvRender3D *r3d, const LnvR3dPipeKey_ *key, LnvGpuPipeline *out_pipe);
LnvResult lnv_r3d_get_post_pipeline_(LnvRender3D *r3d, const LnvR3dPostPipeKey_ *key, LnvGpuPipeline *out_pipe);
LnvResult lnv_r3d_recover_if_needed_(LnvRender3D *r3d);

/* ---- Internal mesh/material helpers (r3d_mesh_mat.c) ----------------------------------------- */
void lnv_r3d_mesh_free_payload_(LnvRender3D *r3d, LnvR3dMesh_ *m);
LnvResult lnv_r3d_mesh_reupload_retained_(LnvRender3D *r3d, uint64_t new_gen);

/* ---- Internal IBL & CSM helpers (r3d_ibl_csm.c) ---------------------------------------------- */
LnvResult lnv_r3d_ibl_init_(LnvRender3D *r3d);
void lnv_r3d_ibl_shutdown_(LnvRender3D *r3d);
void lnv_r3d_ibl_mark_dirty_(LnvRender3D *r3d);
LnvResult lnv_r3d_ibl_ensure_ready_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd);
LnvResult lnv_r3d_csm_ensure_target_(LnvRender3D *r3d, uint32_t cascades);
void lnv_r3d_csm_free_target_(LnvRender3D *r3d);
LnvResult lnv_r3d_get_shadow_pipeline_(LnvRender3D *r3d, const LnvR3dShadowPipeKey_ *key, LnvGpuPipeline *out_pipe);
LnvResult lnv_r3d_get_skybox_pipeline_(LnvRender3D *r3d, const LnvR3dSkyboxPipeKey_ *key, LnvGpuPipeline *out_pipe);
void lnv_r3d_compute_csm_(const LnvR3dCamera *cam, float aspect, LnvVec3 light_dir,
                          const LnvR3dShadowConfig *cfg, uint32_t shadow_map_size,
                          LnvMat4 out_vp[LNV_R3D_MAX_CSM_CASCADES], float out_splits[LNV_R3D_MAX_CSM_CASCADES],
                          uint32_t *out_cascade_count);
void lnv_r3d_record_skybox_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, const LnvR3dEnv_ *env,
                            const LnvR3dCamera *cam, float aspect, float env_intensity, uint32_t msaa);

/* ---- Internal Post-Processing & Particles helpers (r3d_post_particles.c) --------------------- */
LnvResult lnv_r3d_pp_part_init_(LnvRender3D *r3d);
void lnv_r3d_pp_part_shutdown_(LnvRender3D *r3d);
void lnv_r3d_pp_part_mark_dirty_(LnvRender3D *r3d);
LnvResult lnv_r3d_pp_ensure_bloom_(LnvRender3D *r3d);
LnvResult lnv_r3d_pp_ensure_aa_(LnvRender3D *r3d);
void lnv_r3d_pp_record_bloom_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, float threshold, float radius);
LnvResult lnv_r3d_pp_record_aa_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, LnvGpuTexture dst_tex,
                                LnvGpuFormat dst_format, bool dst_encode,
                                LnvGpuLoadOp load_op, LnvColor clear_color,
                                uint32_t vx, uint32_t vy, uint32_t vw, uint32_t vh,
                                LnvR3dAntiAlias mode);
LnvResult lnv_r3d_particles_dispatch_pending_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd);
LnvResult lnv_r3d_particles_record_draws_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd,
                                          const LnvR3dFrame *frame, LnvR3dStats *stats);

#endif /* LUNIVECT_RENDER3D_INTERNAL_H */
