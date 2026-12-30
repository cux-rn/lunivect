/*
 * Lunivect Render3D - 3D meshes, cameras, reverse-Z, MSAA, PBR lighting, IBL, CSM shadows,
 * post-processing, particles, and custom 3D shaders (T6-R3D-01 / T6-R3D-02, RFC-0024).
 * SPDX-License-Identifier: MIT
 *
 * Conventions (RFC-0024 §1.5):
 *  - Right-handed coordinate system, +Y up, camera looks down -Z, column-major LnvMat4.
 *  - Reverse-Z (near 1.0, far 0.0, GREATER_EQUAL, infinite far supported) is active whenever
 *    the GPU device exposes LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE unless disabled via
 *    LNV_R3D_FLAG_FORCE_STANDARD_Z; otherwise standard-Z is used automatically.
 *  - Linear HDR lighting workspace (RGBA16_FLOAT with automatic RGBA8_UNORM fallback) resolved
 *    through tone mapping (default Khronos PBR Neutral) into target->color_texture.
 *  - Strictly depends on Lunivect::GPU (and transitively Lunivect::Core) only.
 *
 * @stability experimental
 */
#ifndef LUNIVECT_RENDER3D_H
#define LUNIVECT_RENDER3D_H

#include "lunivect/core/math.h"
#include "lunivect/gpu.h"

LNV_EXTERN_C_BEGIN

/* ==== Objects & Handle Tags =================================================================== */

typedef struct LnvRender3D LnvRender3D; /* system object, owner-thread */
typedef struct LnvR3dFrame LnvR3dFrame; /* frame-scoped recording handle */

typedef struct LnvR3dMesh           { uint64_t id; } LnvR3dMesh;
typedef struct LnvR3dMaterial       { uint64_t id; } LnvR3dMaterial;
typedef struct LnvR3dEnv            { uint64_t id; } LnvR3dEnv;
typedef struct LnvR3dShader         { uint64_t id; } LnvR3dShader;
typedef struct LnvR3dParticleSystem { uint64_t id; } LnvR3dParticleSystem;

/* Handle type tags (low 8 bits). Render3D owns 0x90..0x9F (07-memory-and-lifetime.md §1). */
#define LNV_HANDLE_TAG_R3D_MESH     0x91u
#define LNV_HANDLE_TAG_R3D_MATERIAL 0x92u
#define LNV_HANDLE_TAG_R3D_ENV      0x93u
#define LNV_HANDLE_TAG_R3D_SHADER   0x94u
#define LNV_HANDLE_TAG_R3D_PARTICLE 0x95u

/* Fixed limits (RFC-0024 §2.1). */
#define LNV_R3D_MAX_JOINTS              256u
#define LNV_R3D_MAX_MORPH_TARGETS       8u
#define LNV_R3D_MAX_CSM_CASCADES        4u
#define LNV_R3D_MAX_FORWARD_LIGHTS      64u
#define LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE 256u
#define LNV_R3D_MAX_CUSTOM_TEXTURES     2u
#define LNV_R3D_MAX_PARTICLES           262144u /* GPU compute path ceiling */
#define LNV_R3D_MAX_PARTICLES_CPU       16384u  /* CPU fallback path ceiling */

/** Axis-aligned bounding box in local or world space. @stability experimental */
typedef struct LnvR3dBounds {
    LnvVec3 min;
    LnvVec3 max;
} LnvR3dBounds;

/* ==== Device Creation, Capabilities & Stats =================================================== */

typedef uint32_t LnvR3dCreateFlags;
#define LNV_R3D_FLAG_DISABLE_HDR          0x01u /* force SDR intermediate target even when RGBA16F exists */
#define LNV_R3D_FLAG_FORCE_STANDARD_Z     0x02u /* disable reverse-Z even when DEPTH_CLIP_ZERO_TO_ONE exists */
#define LNV_R3D_FLAG_DISABLE_FORWARD_PLUS 0x04u /* always use classic Forward path */

/** Creation options for LnvRender3D. Initialize with lnv_r3d_desc_init(). @stability experimental */
typedef struct LnvR3dDesc {
    uint32_t size;                 /* = sizeof(LnvR3dDesc) */
    uint32_t default_msaa_samples; /* 0 -> 1; 1, 2, 4, or 8 (clamped to device support) */
    uint32_t shadow_map_size;      /* 0 -> 2048; power of two in 256..4096 */
    uint32_t max_draw_items;       /* 0 -> 65536; per-frame draw submission cap (hard cap 262144) */
    LnvR3dCreateFlags flags;
} LnvR3dDesc;

LNV_INLINE LnvR3dDesc lnv_r3d_desc_init(void)
{
#ifdef __cplusplus
    LnvR3dDesc d = {};
#else
    LnvR3dDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvR3dDesc);
    return d;
}

/** Active Render3D runtime capabilities and selected formats. @stability experimental */
typedef struct LnvR3dCaps {
    uint32_t size;                 /* = sizeof(LnvR3dCaps); Class-2 prefix-written output */
    LnvGpuFormat hdr_format;       /* chosen scene color format (RGBA16_FLOAT or RGBA8_UNORM fallback) */
    LnvGpuFormat depth_format;     /* chosen depth format (D32_FLOAT / D32_FLOAT_S8_UINT / D24S8 / D16) */
    uint32_t max_msaa_samples;     /* max MSAA usable on hdr_format + depth_format */
    uint32_t max_lights_per_frame; /* 64 (Forward) or 1024 (Forward+ when compute available) */
    uint32_t max_joints_per_skin;  /* 256 */
    uint32_t max_morph_targets;    /* 8 */
    uint32_t max_particles_gpu;    /* up to LNV_R3D_MAX_PARTICLES when gpu_particles_compute; else 0 */
    uint32_t max_particles_cpu;    /* CPU fallback particle cap (LNV_R3D_MAX_PARTICLES_CPU) */
    bool reverse_z_active;
    bool hdr_active;
    bool csm_uses_texture_array;   /* true on 2D_ARRAY RT devices; false uses 2D atlas tile fallback */
    bool forward_plus_active;      /* true when COMPUTE + STORAGE_BUFFERS Forward+ path active */
    bool gpu_particles_compute;    /* true when compute particle simulation active */
    bool gpu_morph_storage;        /* true when VERTEX_STORAGE_BUFFERS used; false uses texture/fallback */
} LnvR3dCaps;

LNV_INLINE LnvR3dCaps lnv_r3d_caps_init(void)
{
#ifdef __cplusplus
    LnvR3dCaps c = {};
#else
    LnvR3dCaps c = {0};
#endif
    c.size = (uint32_t)sizeof(LnvR3dCaps);
    return c;
}

/** Per-frame Render3D submission statistics from the last completed lnv_r3d_end(). @stability experimental */
typedef struct LnvR3dStats {
    uint32_t size;                 /* = sizeof(LnvR3dStats) */
    uint32_t draw_calls;
    uint32_t shadow_draw_calls;
    uint32_t instanced_batches;
    uint32_t total_instances;
    uint32_t triangles;
    uint32_t culled_items;
    uint32_t active_lights;
    uint64_t upload_bytes;
    double gpu_time_ms;            /* 0.0 when GPU timestamp queries unavailable */
} LnvR3dStats;

LNV_INLINE LnvR3dStats lnv_r3d_stats_init(void)
{
#ifdef __cplusplus
    LnvR3dStats s = {};
#else
    LnvR3dStats s = {0};
#endif
    s.size = (uint32_t)sizeof(LnvR3dStats);
    return s;
}

/**
 * Create a Render3D instance on `device`. Queries device capabilities and format features,
 * selects depth and HDR formats, creates built-in shaders and default 1x1 textures.
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (no usable depth format),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_r3d`; destroy with lnv_r3d_destroy before `device`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_create(LnvGpuDevice *device, const LnvR3dDesc *desc, LnvRender3D **out_r3d);

/**
 * Destroy a Render3D instance and all remaining meshes, materials, environments, and internal
 * GPU resources owned by it. Accepts NULL. Must not be called while an LnvR3dFrame is open.
 * @return void.
 * @ownership Releases `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_destroy(LnvRender3D *r3d);

/**
 * Query active Render3D capabilities (Class-2 prefix-written output, RFC-0021 §4.2).
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @ownership Borrows `r3d` and `out_caps`.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_caps(const LnvRender3D *r3d, LnvR3dCaps *out_caps);

/**
 * Query statistics from the last completed frame (Class-2 prefix-written output).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `r3d` and `out_stats`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_stats(const LnvRender3D *r3d, LnvR3dStats *out_stats);

/* ==== Meshes, Skinning & Morph Targets ======================================================== */

typedef uint32_t LnvR3dMeshFlags;
#define LNV_R3D_MESH_DYNAMIC         0x01u /* allow frequent lnv_r3d_mesh_update (e.g. voxel chunks) */
#define LNV_R3D_MESH_RETAIN_CPU_COPY 0x02u /* keep CPU shadow copy for automatic rebuild on device loss */

typedef uint32_t LnvR3dIndexFormat;
#define LNV_R3D_INDEX_NONE   0u
#define LNV_R3D_INDEX_UINT16 1u
#define LNV_R3D_INDEX_UINT32 2u

/** Sub-range of indices/vertices within an LnvR3dMesh. @stability experimental */
typedef struct LnvR3dSubmesh {
    uint32_t index_offset;       /* in indices (or vertices when index_format == NONE) */
    uint32_t index_count;        /* must be > 0 */
    int32_t  vertex_offset;      /* added to index (rebased internally if !DRAW_BASE_VERTEX) */
    LnvGpuTopology topology;     /* TRIANGLE_LIST, LINE_LIST, or POINT_LIST */
    LnvR3dBounds bounds;         /* local-space AABB; if min > max on any axis, auto-computed */
} LnvR3dSubmesh;

/** Per-target vertex delta streams for morph target deformation. @stability experimental */
typedef struct LnvR3dMorphTargetData {
    const LnvVec3 *position_deltas; /* required; length == vertex_count */
    const LnvVec3 *normal_deltas;   /* optional; length == vertex_count */
    const LnvVec3 *tangent_deltas;  /* optional; length == vertex_count */
} LnvR3dMorphTargetData;

/** Descriptor for creating or updating an LnvR3dMesh. @stability experimental */
typedef struct LnvR3dMeshDesc {
    uint32_t size;                              /* = sizeof(LnvR3dMeshDesc) */
    uint32_t vertex_count;                      /* 1 .. 8,000,000 */
    const LnvVec3  *positions;                  /* required; length == vertex_count */
    const LnvVec3  *normals;                    /* optional; NULL -> +Y default */
    const LnvVec4  *tangents;                   /* optional; xyz tangent, w = +/-1 handedness */
    const LnvVec2  *uv0;                        /* optional */
    const LnvVec2  *uv1;                        /* optional */
    const LnvColor8 *colors;                    /* optional; RGBA8 vertex color */
    const uint16_t *joints;                     /* optional; 4 * vertex_count (each < LNV_R3D_MAX_JOINTS) */
    const float    *weights;                    /* optional; 4 * vertex_count (must pair with joints) */
    LnvR3dIndexFormat index_format;
    const void     *indices;                    /* required iff index_format != NONE */
    uint32_t        index_count;                /* 0 iff index_format == NONE; <= 24,000,000 */
    const LnvR3dSubmesh *submeshes;             /* optional; NULL -> single TRIANGLE_LIST submesh */
    uint32_t        submesh_count;              /* <= 1,024 */
    const LnvR3dMorphTargetData *morph_targets; /* optional; <= LNV_R3D_MAX_MORPH_TARGETS (8) */
    uint32_t        morph_target_count;
    LnvR3dMeshFlags flags;
    const char     *debug_name;                 /* optional, copied */
} LnvR3dMeshDesc;

LNV_INLINE LnvR3dMeshDesc lnv_r3d_mesh_desc_init(void)
{
#ifdef __cplusplus
    LnvR3dMeshDesc d = {};
#else
    LnvR3dMeshDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvR3dMeshDesc);
    return d;
}

/**
 * Create a 3D mesh and upload vertex/index buffers to the GPU.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_mesh`; destroy with lnv_r3d_mesh_destroy before `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_mesh_create(LnvRender3D *r3d, const LnvR3dMeshDesc *desc, LnvR3dMesh *out_mesh);

/**
 * Replace the vertex/index/submesh data of an existing mesh (and recover it after device loss).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `r3d` and `desc`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_mesh_update(LnvRender3D *r3d, LnvR3dMesh mesh, const LnvR3dMeshDesc *desc);

/**
 * Return the local-space AABB enclosing all submeshes of `mesh`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `r3d` and `out_bounds`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_mesh_bounds(const LnvRender3D *r3d, LnvR3dMesh mesh, LnvR3dBounds *out_bounds);

/**
 * Destroy a mesh handle and release its GPU buffers. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `mesh`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_mesh_destroy(LnvRender3D *r3d, LnvR3dMesh mesh);

/* ==== Materials =============================================================================== */

typedef uint32_t LnvR3dMaterialKind;
#define LNV_R3D_MATERIAL_PBR    0u /* glTF 2.0 metallic-roughness */
#define LNV_R3D_MATERIAL_UNLIT  1u /* KHR_materials_unlit */
#define LNV_R3D_MATERIAL_CUSTOM 2u /* user LnvR3dShader (render3d_custom.hlsli) */

typedef uint32_t LnvR3dAlphaMode;
#define LNV_R3D_ALPHA_OPAQUE 0u
#define LNV_R3D_ALPHA_MASK   1u /* discard if alpha < alpha_cutoff */
#define LNV_R3D_ALPHA_BLEND  2u /* sorted back-to-front, depth write off */

/** 2D texture coordinate transform (KHR_texture_transform). @stability experimental */
typedef struct LnvR3dUvTransform {
    LnvVec2 offset;
    LnvVec2 scale;    /* {0,0} treated as {1,1} */
    float   rotation; /* radians */
} LnvR3dUvTransform;

/** Borrowed 2D texture + sampler slot with UV set and transform. @stability experimental */
typedef struct LnvR3dTextureSlot {
    LnvGpuTexture     texture;   /* borrowed 2D SAMPLED texture; {0} = built-in default */
    LnvGpuSampler     sampler;   /* borrowed; {0} = built-in linear-mipmap repeat sampler */
    uint32_t          uv_set;    /* 0 or 1 */
    LnvR3dUvTransform transform; /* KHR_texture_transform */
} LnvR3dTextureSlot;

/** Material parameters (glTF 2.0 metallic-roughness, unlit, or custom). @stability experimental */
typedef struct LnvR3dMaterialDesc {
    uint32_t           size;                   /* = sizeof(LnvR3dMaterialDesc) */
    LnvR3dMaterialKind kind;
    LnvR3dAlphaMode    alpha_mode;
    float              alpha_cutoff;           /* default 0.5f when MASK */
    bool               double_sided;
    bool               cast_shadows;           /* default true */
    bool               receive_shadows;        /* default true */

    /* PBR / Unlit parameters (linear space) */
    LnvColor           base_color_factor;      /* default {1,1,1,1} */
    float              metallic_factor;        /* default 1.0f (glTF 2.0) */
    float              roughness_factor;       /* default 1.0f (glTF 2.0) */
    LnvVec3            emissive_factor;        /* linear HDR; default {0,0,0} */
    float              normal_scale;           /* default 1.0f */
    float              occlusion_strength;     /* default 1.0f */

    LnvR3dTextureSlot  base_color_tex;         /* sRGB texture recommended (RGBA8_UNORM_SRGB) */
    LnvR3dTextureSlot  metallic_roughness_tex; /* linear: G = roughness, B = metallic */
    LnvR3dTextureSlot  normal_tex;             /* linear tangent-space XYZ */
    LnvR3dTextureSlot  occlusion_tex;          /* linear R channel */
    LnvR3dTextureSlot  emissive_tex;           /* sRGB or HDR */

    /* Custom shader parameters (used when kind == LNV_R3D_MATERIAL_CUSTOM) */
    LnvR3dShader       custom_shader;
    const void        *custom_uniforms;        /* copied; size <= LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE */
    uint32_t           custom_uniform_size;
    LnvR3dTextureSlot  custom_textures[LNV_R3D_MAX_CUSTOM_TEXTURES];
    const char        *debug_name;             /* optional, copied */
} LnvR3dMaterialDesc;

LNV_INLINE LnvR3dMaterialDesc lnv_r3d_material_desc_init(void)
{
#ifdef __cplusplus
    LnvR3dMaterialDesc d = {};
#else
    LnvR3dMaterialDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvR3dMaterialDesc);
    d.kind = LNV_R3D_MATERIAL_PBR;
    d.alpha_mode = LNV_R3D_ALPHA_OPAQUE;
    d.alpha_cutoff = 0.5f;
    d.cast_shadows = true;
    d.receive_shadows = true;
    d.base_color_factor.r = 1.0f;
    d.base_color_factor.g = 1.0f;
    d.base_color_factor.b = 1.0f;
    d.base_color_factor.a = 1.0f;
    d.metallic_factor = 1.0f;
    d.roughness_factor = 1.0f;
    d.normal_scale = 1.0f;
    d.occlusion_strength = 1.0f;
    return d;
}

/**
 * Create a 3D material. Referenced GPU textures and samplers are borrowed handles.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_NOT_IMPLEMENTED
 *         (custom shaders before T6-R3D-02), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_mat`; destroy with lnv_r3d_material_destroy before `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_material_create(LnvRender3D *r3d, const LnvR3dMaterialDesc *desc, LnvR3dMaterial *out_mat);

/**
 * Update all parameters of an existing material.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_NOT_IMPLEMENTED,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `r3d` and `desc`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_material_update(LnvRender3D *r3d, LnvR3dMaterial mat, const LnvR3dMaterialDesc *desc);

/**
 * Destroy a material handle. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `mat`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_material_destroy(LnvRender3D *r3d, LnvR3dMaterial mat);

/* ==== Camera, Lights, Environment IBL, Shadows & Post-Processing ============================== */

typedef uint32_t LnvR3dProjectionKind;
#define LNV_R3D_PROJ_PERSPECTIVE  0u
#define LNV_R3D_PROJ_ORTHOGRAPHIC 1u

/** 3D camera parameters (right-handed, -Z forward). @stability experimental */
typedef struct LnvR3dCamera {
    uint32_t             size;         /* = sizeof(LnvR3dCamera) */
    LnvR3dProjectionKind projection;
    LnvMat4              view;         /* world -> camera (right-handed, -Z forward) */
    float                fov_y_rad;    /* perspective vertical FOV in (0, pi); default ~pi/3 */
    float                aspect;       /* width / height; 0 = auto from target viewport */
    float                ortho_width;  /* orthographic width in world units */
    float                ortho_height; /* orthographic height in world units; 0 = ortho_width / aspect */
    float                z_near;       /* > 0 for perspective */
    float                z_far;        /* > z_near, or 0 for infinite reverse-Z (clamped on standard-Z) */
} LnvR3dCamera;

LNV_INLINE LnvR3dCamera lnv_r3d_camera_init(void)
{
#ifdef __cplusplus
    LnvR3dCamera c = {};
#else
    LnvR3dCamera c = {0};
#endif
    c.size = (uint32_t)sizeof(LnvR3dCamera);
    c.projection = LNV_R3D_PROJ_PERSPECTIVE;
    c.view.m[0] = 1.0f;
    c.view.m[5] = 1.0f;
    c.view.m[10] = 1.0f;
    c.view.m[15] = 1.0f;
    c.fov_y_rad = 1.04719755f; /* pi / 3 */
    c.z_near = 0.1f;
    c.z_far = 0.0f;
    return c;
}

/**
 * Construct a right-handed look-at view matrix (camera looks from `eye` toward `target` along -Z).
 * Returns identity if `eye == target` or `up` is parallel to the view direction.
 * @return Column-major world-to-camera LnvMat4.
 * @ownership Value return.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvMat4 lnv_r3d_mat4_look_at(LnvVec3 eye, LnvVec3 target, LnvVec3 up);

typedef uint32_t LnvR3dLightKind;
#define LNV_R3D_LIGHT_DIRECTIONAL 0u
#define LNV_R3D_LIGHT_POINT       1u
#define LNV_R3D_LIGHT_SPOT        2u

/** Dynamic scene light (KHR_lights_punctual units). @stability experimental */
typedef struct LnvR3dLight {
    uint32_t        size;           /* = sizeof(LnvR3dLight) */
    LnvR3dLightKind kind;
    LnvVec3         position;       /* world space (POINT / SPOT) */
    LnvVec3         direction;      /* normalized world direction light shines toward (DIRECTIONAL / SPOT) */
    LnvVec3         color;          /* linear RGB >= 0 */
    float           intensity;      /* lux (DIRECTIONAL) or candela (POINT / SPOT) */
    float           range;          /* > 0 attenuation cutoff; 0 = unbounded */
    float           inner_cone_rad; /* SPOT: [0, outer_cone_rad] */
    float           outer_cone_rad; /* SPOT: (0, pi/2] */
    bool            cast_shadows;   /* primary directional light casts CSM shadows */
} LnvR3dLight;

LNV_INLINE LnvR3dLight lnv_r3d_light_init(void)
{
#ifdef __cplusplus
    LnvR3dLight l = {};
#else
    LnvR3dLight l = {0};
#endif
    l.size = (uint32_t)sizeof(LnvR3dLight);
    l.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    l.direction.y = -1.0f;
    l.color.x = 1.0f;
    l.color.y = 1.0f;
    l.color.z = 1.0f;
    l.intensity = 1.0f;
    l.outer_cone_rad = 0.78539816f; /* pi / 4 */
    return l;
}

/** Options for prefiltering an environment cubemap for IBL. @stability experimental */
typedef struct LnvR3dEnvDesc {
    uint32_t    size;           /* = sizeof(LnvR3dEnvDesc) */
    uint32_t    cubemap_size;   /* 0 -> 256; power of two in 64..1024 */
    uint32_t    prefilter_size; /* 0 -> 128; power of two in 32..512 */
    const char *debug_name;
} LnvR3dEnvDesc;

LNV_INLINE LnvR3dEnvDesc lnv_r3d_env_desc_init(void)
{
#ifdef __cplusplus
    LnvR3dEnvDesc d = {};
#else
    LnvR3dEnvDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvR3dEnvDesc);
    return d;
}

/** Procedural sky + sun environment descriptor. @stability experimental */
typedef struct LnvR3dProceduralSkyDesc {
    uint32_t size;          /* = sizeof(LnvR3dProceduralSkyDesc) */
    LnvVec3  sun_direction; /* normalized direction toward sun */
    LnvVec3  zenith_color;  /* linear RGB */
    LnvVec3  horizon_color; /* linear RGB */
    LnvVec3  ground_color;  /* linear RGB */
    float    sun_intensity;
    uint32_t cubemap_size;  /* 0 -> 256 */
} LnvR3dProceduralSkyDesc;

LNV_INLINE LnvR3dProceduralSkyDesc lnv_r3d_procedural_sky_desc_init(void)
{
#ifdef __cplusplus
    LnvR3dProceduralSkyDesc d = {};
#else
    LnvR3dProceduralSkyDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvR3dProceduralSkyDesc);
    d.sun_direction.x = 0.4f;
    d.sun_direction.y = 0.8f;
    d.sun_direction.z = 0.45f;
    d.zenith_color.x = 0.12f;
    d.zenith_color.y = 0.28f;
    d.zenith_color.z = 0.65f;
    d.horizon_color.x = 0.55f;
    d.horizon_color.y = 0.70f;
    d.horizon_color.z = 0.85f;
    d.ground_color.x = 0.14f;
    d.ground_color.y = 0.13f;
    d.ground_color.z = 0.12f;
    d.sun_intensity = 4.0f;
    return d;
}

/**
 * Create an IBL environment from an equirectangular 2D texture.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_env`; destroy with lnv_r3d_env_destroy before `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_env_create_from_equirect(LnvRender3D *r3d, LnvGpuTexture equirect_2d,
                                                   const LnvR3dEnvDesc *desc, LnvR3dEnv *out_env);

/**
 * Create an IBL environment from an existing 6-face cubemap texture.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_env`; destroy with lnv_r3d_env_destroy before `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_env_create_from_cubemap(LnvRender3D *r3d, LnvGpuTexture cubemap,
                                                  const LnvR3dEnvDesc *desc, LnvR3dEnv *out_env);

/**
 * Create a procedural sky IBL environment.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_env`; destroy with lnv_r3d_env_destroy before `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_env_create_procedural_sky(LnvRender3D *r3d, const LnvR3dProceduralSkyDesc *desc,
                                                    LnvR3dEnv *out_env);

/**
 * Destroy an IBL environment handle. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `env`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_env_destroy(LnvRender3D *r3d, LnvR3dEnv env);

/** Cascaded Shadow Map configuration for the primary shadow-casting directional light. @stability experimental */
typedef struct LnvR3dShadowConfig {
    uint32_t size;          /* = sizeof(LnvR3dShadowConfig) */
    uint32_t cascade_count; /* 0 -> 3; 1..LNV_R3D_MAX_CSM_CASCADES (4) */
    float    max_distance;  /* world units; 0 -> 100.0f */
    float    split_lambda;  /* practical split blend in [0, 1]; default 0.75f */
    float    depth_bias;    /* default 0.0005f */
    float    normal_bias;   /* default 0.02f */
    float    pcf_radius;    /* texels; default 1.5f */
} LnvR3dShadowConfig;

LNV_INLINE LnvR3dShadowConfig lnv_r3d_shadow_config_init(void)
{
#ifdef __cplusplus
    LnvR3dShadowConfig s = {};
#else
    LnvR3dShadowConfig s = {0};
#endif
    s.size = (uint32_t)sizeof(LnvR3dShadowConfig);
    s.cascade_count = 3u;
    s.max_distance = 100.0f;
    s.split_lambda = 0.75f;
    s.depth_bias = 0.0005f;
    s.normal_bias = 0.02f;
    s.pcf_radius = 1.5f;
    return s;
}

typedef uint32_t LnvR3dToneMap;
#define LNV_R3D_TONEMAP_NONE    0u /* clamp linear->sRGB only */
#define LNV_R3D_TONEMAP_NEUTRAL 1u /* Khronos PBR Neutral (default, RFC-0024 OQ-1) */
#define LNV_R3D_TONEMAP_ACES    2u /* fitted ACES filmic */
#define LNV_R3D_TONEMAP_AGX     3u /* AgX default */

typedef uint32_t LnvR3dAntiAlias;
#define LNV_R3D_AA_NONE 0u
#define LNV_R3D_AA_FXAA 1u
#define LNV_R3D_AA_SMAA 2u

typedef uint32_t LnvR3dFogMode;
#define LNV_R3D_FOG_NONE   0u
#define LNV_R3D_FOG_LINEAR 1u
#define LNV_R3D_FOG_EXP    2u
#define LNV_R3D_FOG_EXP2   3u

/** Post-processing, tone mapping, color grading, and distance fog settings. @stability experimental */
typedef struct LnvR3dPostProcess {
    uint32_t        size;            /* = sizeof(LnvR3dPostProcess) */
    LnvR3dToneMap   tone_map;
    float           exposure;        /* linear multiplier; <= 0 -> 1.0f */
    LnvR3dAntiAlias anti_alias;
    bool            bloom_enabled;
    float           bloom_threshold; /* linear HDR; default 1.0f */
    float           bloom_intensity; /* default 0.15f */
    float           bloom_radius;    /* filter radius; default 1.0f */
    /* Color grading */
    float           saturation;      /* 1.0 = neutral */
    float           contrast;        /* 1.0 = neutral */
    LnvVec3         tint;            /* linear multiplier; {0,0,0} -> {1,1,1} */
    /* Distance fog */
    LnvR3dFogMode   fog_mode;
    LnvVec3         fog_color;       /* linear RGB */
    float           fog_start;       /* LINEAR */
    float           fog_end;         /* LINEAR */
    float           fog_density;     /* EXP / EXP2 */
} LnvR3dPostProcess;

LNV_INLINE LnvR3dPostProcess lnv_r3d_post_process_init(void)
{
#ifdef __cplusplus
    LnvR3dPostProcess p = {};
#else
    LnvR3dPostProcess p = {0};
#endif
    p.size = (uint32_t)sizeof(LnvR3dPostProcess);
    p.tone_map = LNV_R3D_TONEMAP_NEUTRAL;
    p.exposure = 1.0f;
    p.bloom_threshold = 1.0f;
    p.bloom_intensity = 0.15f;
    p.bloom_radius = 1.0f;
    p.saturation = 1.0f;
    p.contrast = 1.0f;
    p.tint.x = 1.0f;
    p.tint.y = 1.0f;
    p.tint.z = 1.0f;
    return p;
}

/* ==== Frame Recording & Submission ============================================================ */

/** Render target and per-frame environment/shadow/post parameters. @stability experimental */
typedef struct LnvR3dTarget {
    uint32_t           size;          /* = sizeof(LnvR3dTarget) */
    LnvGpuTexture      color_texture; /* RENDER_TARGET; RGBA8/BGRA8 (UNORM or _SRGB) or RGBA16_FLOAT */
    LnvRect            viewport_px;   /* physical pixels; w==0||h==0 -> full texture */
    LnvGpuLoadOp       load;          /* CLEAR or LOAD */
    LnvColor           clear_color;   /* linear RGBA, not premultiplied. With an alpha below 1 the picture comes out premultiplied, as
                                         2D takes textures; with LOAD use {0,0,0,0} */
    uint32_t           msaa_samples;  /* 0 -> LnvR3dDesc::default_msaa_samples */
    int64_t            time_ns;       /* elapsed ns passed to shaders */
    LnvR3dEnv          env;           /* {0} = neutral ambient fallback */
    float              env_intensity; /* <= 0 -> 1.0f when env valid */
    bool               draw_skybox;
    LnvR3dShadowConfig shadows;       /* zeroed -> defaults */
    LnvR3dPostProcess  post;          /* zeroed -> defaults */
    LnvGpuEncoding     encoding;      /* how colours are written (RFC-0055); LNV_GPU_ENCODING_EXTENDED_SRGB for a texture that 2D is
                                         drawn into with the same value; the result of tone mapping stays between 0 and 1 */
} LnvR3dTarget;

LNV_INLINE LnvR3dTarget lnv_r3d_target_init(void)
{
#ifdef __cplusplus
    LnvR3dTarget t = {};
#else
    LnvR3dTarget t = {0};
#endif
    t.size = (uint32_t)sizeof(LnvR3dTarget);
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color.a = 1.0f;
    t.env_intensity = 1.0f;
    t.shadows = lnv_r3d_shadow_config_init();
    t.post = lnv_r3d_post_process_init();
    return t;
}

/** Per-instance transform and linear tint for instanced mesh drawing. @stability experimental */
typedef struct LnvR3dInstance {
    LnvMat4  world;
    LnvColor tint;    /* linear multiplier; {0,0,0,0} -> {1,1,1,1} */
    uint32_t user_id; /* optional picking / debug tag */
    uint32_t pad_;
} LnvR3dInstance;

/**
 * Begin recording a 3D frame. Requires an open GPU frame (lnv_gpu_begin_frame) and no other
 * open LnvR3dFrame on `r3d`. Automatically handles device-loss generation recovery.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_NOT_IMPLEMENTED (when `target->post.anti_alias == LNV_R3D_AA_SMAA`),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership `out_frame` is borrowed from `r3d` and valid until lnv_r3d_end().
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_begin(LnvRender3D *r3d, const LnvR3dTarget *target, const LnvR3dCamera *camera,
                                LnvR3dFrame **out_frame);

/**
 * Finish recording `frame`, execute culling/sorting/batching, and record GPU passes.
 * If `cmd == NULL`, acquires and submits an internal command buffer; otherwise records into
 * `cmd` (must be outside any GPU render/compute pass). Always closes `frame`.
 * @return LNV_OK, or the sticky frame error, or GPU submission / allocation error.
 * @ownership Closes `frame`; borrows `r3d` and `cmd`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_end(LnvRender3D *r3d, LnvR3dFrame *frame, LnvGpuCommandBuffer *cmd);

/**
 * Return the first sticky error recorded on `frame` (LNV_OK if none).
 * @return LNV_OK or sticky error code (LNV_ERR_INVALID_ARGUMENT if `frame == NULL`).
 * @ownership Borrows `frame`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_frame_error(const LnvR3dFrame *frame);

/**
 * Add a dynamic light to the current frame (sticky error on overflow or invalid input).
 * @return void.
 * @ownership Borrows `frame` and `light`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_frame_add_light(LnvR3dFrame *frame, const LnvR3dLight *light);

/**
 * Submit a single mesh submesh draw item (eligible for automatic GPU instancing batching).
 * @return void (sets sticky error on `frame` on invalid/stale handles or limits).
 * @ownership Borrows `frame` and `world_matrix`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_frame_draw_mesh(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                                     LnvR3dMaterial mat, const LnvMat4 *world_matrix);

/**
 * Submit an explicitly instanced mesh submesh draw batch (`count` instances).
 * @return void (sets sticky error on `frame` on invalid/stale handles or limits).
 * @ownership Borrows `frame` and `instances`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_frame_draw_mesh_instanced(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                                               LnvR3dMaterial mat, const LnvR3dInstance *instances, uint32_t count);

/**
 * Submit a skinned and/or morph-target deformed mesh submesh draw (Phase 6d / T6-R3D-02).
 * Applies morph targets in object space followed by 3x4 linear-blend GPU skinning, and
 * deforms shadow-pass geometry consistently when the material casts shadows.
 * @return void (errors recorded as sticky frame error).
 * @ownership Borrows `frame`, `world_matrix`, `joint_matrices`, `morph_weights`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_frame_draw_mesh_skinned(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                                             LnvR3dMaterial mat, const LnvMat4 *world_matrix,
                                             const LnvMat4 *joint_matrices, uint32_t joint_count,
                                             const float *morph_weights, uint32_t morph_count);

/**
 * Submit a 3D particle system draw (Phase 6e / T6-R3D-02).
 * @return void (errors recorded as sticky frame error).
 * @ownership Borrows `frame` and `world_matrix`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_frame_draw_particles(LnvR3dFrame *frame, LnvR3dParticleSystem particles,
                                          const LnvMat4 *world_matrix);

/* ==== 3D Particle Systems (Phase 6e / T6-R3D-02) ============================================== */

typedef uint32_t LnvR3dParticleBlend;
#define LNV_R3D_PARTICLE_BLEND_ALPHA    0u
#define LNV_R3D_PARTICLE_BLEND_ADDITIVE 1u

/** Descriptor for creating a 3D particle system. @stability experimental */
typedef struct LnvR3dParticleDesc {
    uint32_t            size;                /* = sizeof(LnvR3dParticleDesc) */
    uint32_t            max_particles;       /* 1 .. active path cap */
    LnvGpuTexture       sprite_texture;      /* borrowed 2D SAMPLED texture; {0} = soft circle */
    LnvGpuSampler       sampler;             /* borrowed; {0} = default linear clamp */
    LnvR3dParticleBlend blend;
    float               emit_rate;           /* particles / second */
    float               lifetime_min;        /* seconds > 0 */
    float               lifetime_max;
    float               size_start;          /* world units */
    float               size_end;
    LnvColor            color_start;         /* linear HDR RGBA */
    LnvColor            color_end;
    LnvVec3             gravity;
    LnvVec3             initial_velocity_min;
    LnvVec3             initial_velocity_max;
    bool                prefer_gpu_compute;
    const char         *debug_name;
} LnvR3dParticleDesc;

LNV_INLINE LnvR3dParticleDesc lnv_r3d_particle_desc_init(void)
{
#ifdef __cplusplus
    LnvR3dParticleDesc d = {};
#else
    LnvR3dParticleDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvR3dParticleDesc);
    d.max_particles = 256u;
    d.lifetime_min = 1.0f;
    d.lifetime_max = 1.0f;
    d.size_start = 0.25f;
    d.size_end = 0.05f;
    d.color_start.r = 1.0f;
    d.color_start.g = 1.0f;
    d.color_start.b = 1.0f;
    d.color_start.a = 1.0f;
    d.prefer_gpu_compute = true;
    return d;
}

/**
 * Create a 3D particle system (Phase 6e / T6-R3D-02).
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_ps`; destroy with lnv_r3d_particles_destroy before `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_particles_create(LnvRender3D *r3d, const LnvR3dParticleDesc *desc,
                                           LnvR3dParticleSystem *out_ps);

/**
 * Advance particle simulation by `dt_sec` seconds (Phase 6e / T6-R3D-02).
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_particles_step(LnvRender3D *r3d, LnvR3dParticleSystem ps, float dt_sec);

/**
 * Emit `count` particles immediately (Phase 6e / T6-R3D-02).
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_particles_burst(LnvRender3D *r3d, LnvR3dParticleSystem ps, uint32_t count);

/**
 * Destroy a 3D particle system handle. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `ps`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_particles_destroy(LnvRender3D *r3d, LnvR3dParticleSystem ps);

/* ==== Custom 3D Shaders (Phase 6f / T6-R3D-02) ================================================ */

typedef uint32_t LnvR3dShaderMode;
#define LNV_R3D_SHADER_SURFACE_PBR 0u /* user implements LnvR3dSurface lnv_r3d_surface(LnvR3dFragInput i) */
#define LNV_R3D_SHADER_UNLIT       1u /* user implements float4 lnv_r3d_unlit(LnvR3dFragInput i) */

/** Descriptor for creating a custom 3D surface or unlit shader. @stability experimental */
typedef struct LnvR3dShaderDesc {
    uint32_t                size;           /* = sizeof(LnvR3dShaderDesc) */
    LnvR3dShaderMode        mode;
    const LnvGpuShaderDesc *fragment;       /* one entry per shader format */
    uint32_t                fragment_count;
    uint32_t                uniform_size;   /* <= LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE (256) */
    const char             *debug_name;
} LnvR3dShaderDesc;

LNV_INLINE LnvR3dShaderDesc lnv_r3d_shader_desc_init(void)
{
#ifdef __cplusplus
    LnvR3dShaderDesc d = {};
#else
    LnvR3dShaderDesc d = {0};
#endif
    d.size = (uint32_t)sizeof(LnvR3dShaderDesc);
    return d;
}

/**
 * Create a custom 3D shader from shaderc --render3d-custom bytecode (Phase 6f / T6-R3D-02).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_shader`; destroy with lnv_r3d_shader_destroy before `r3d`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_shader_create(LnvRender3D *r3d, const LnvR3dShaderDesc *desc, LnvR3dShader *out_shader);

/**
 * Destroy a custom 3D shader handle. Accepts zero or stale handles silently.
 * @return void.
 * @ownership Releases `shader`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API void lnv_r3d_shader_destroy(LnvRender3D *r3d, LnvR3dShader shader);

LNV_EXTERN_C_END

#endif /* LUNIVECT_RENDER3D_H */
