# RFC-0024: Render3D、Scene3D、ModelImport 与 Viewport3D 公共 API

- 状态：**Accepted（2026-12-15，Claude，PR #265；OQ-1–OQ-4 均采用方案 A）**
- 作者：Neon
- 审查者：Claude（首席架构师）
- 日期：2026-12-15
- 关联任务 / ADR / RFC：`T6-RFC-02`、`T6-R3D-01`、`T6-R3D-02`、`T6-S3D-01`、`T6-VAL-01`、`RFC-0022`（PR #218/#244，GPU 3D/计算扩展）、`RFC-0021`（C ABI 与结构体演进）、`RFC-0023`（`Lunivect::Ext` 与 `DockSpace`）、`ADR-0019`（D3D12）、`ADR-0020`（GLES 3.0 / GL 3.3）、`ADR-0022`（`cgltf` 与 OBJ 导入、`Lunivect::Ext::ModelImport`）、`docs/rendering/03-renderer3d-scene3d.md`、`docs/architecture/04-modules.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`、`docs/performance/01-budget.md` §5、`docs/tasks/phase5-7-taskbook.md`（§2 第 7 项、§4.2）

---

## 1. 动机、范围与模块边界

### 1.1 目标与定位

对齐 `docs/rendering/03-renderer3d-scene3d.md` 与 2026-12-14 负责人决定（1.0 纳入 Phase 6 3D 栈），本 RFC 定义 Lunivect 3D 体系的完整公共 C17/C++17 API 契约，服务三类一等场景：

1. **GUI 内嵌 3D 视口与模型查看器**（例子 `examples/model-viewer`、CAD/编辑器/逆向分析工具内嵌 `Viewport3D`）；
2. **中小型 3D 游戏与交互场景**（如 `B-R3D-VOXEL` 方块世界、实例化场景、带阴影与粒子）；
3. **跨五后端一致行为**（D3D11、D3D12、Vulkan、Metal，以及 Phase 7 的 OpenGL ES 3.0 / 桌面 OpenGL 3.3 核心子集自动降级）。

### 1.2 明确非目标（1.0 之外）

- 延迟渲染（Deferred Rendering）、光线追踪、实时全局光照（GI）、完整物理引擎、地形/植被系统、大世界流式加载、可视化着色器节点图、动画状态机编辑器；
- Draco / meshopt / KTX2（BasisU）压缩 glTF 扩展（按 `ADR-0022` §2.3 留 1.x 另写 ADR）；
- 多队列异步计算（1.0 全程单图形/计算队列顺序提交）。

### 1.3 四模块分层、CMake 开关与依赖图

| 模块 / CMake 目标 | `modules.json` 键 | CMake 开关 | 公共头文件 | 源码目录 | 严格依赖边 |
|---|---|---|---|---|---|
| **`Lunivect::Render3D`** | `render3d` | `LNV_ENABLE_RENDER3D`（默认 `ON`） | `include/lunivect/render3d.h`、`include/lunivect/shaders/render3d_custom.hlsli` | `src/render3d/` | `gpu`（传递 `core`） |
| **`Lunivect::Scene3D`** | `scene3d` | `LNV_ENABLE_SCENE3D`（默认 `ON`，`RENDER3D=OFF` 时强制 `OFF`） | `include/lunivect/scene3d.h` | `src/scene3d/` | `render3d`, `animation` |
| **`Lunivect::Ext::ModelImport`** | `ext_model_import` | `LNV_ENABLE_MODEL_IMPORT`（默认 `ON`，`SCENE3D=OFF` 时强制 `OFF`） | `include/lunivect/ext/model_import.h` | `src/ext/model_import/` | `scene3d`；可选 `image` |
| **`Lunivect::Ext::Viewport3D`** | `ext_viewport3d` | `LNV_ENABLE_VIEWPORT3D`（默认 `ON`，`UI=OFF` 或 `SCENE3D=OFF` 时强制 `OFF`） | `include/lunivect/ext/viewport3d.h` | `src/ext/viewport3d/` | `ui`, `scene3d` |

硬性隔离约束：
1. `Lunivect::Render3D` **绝不**依赖 `UI`、`Text`、`Image`、`Animation` 或 `cgltf`；
2. `Lunivect::Ext::Viewport3D` 与 `RFC-0023` 的纯 2D 工具库 `Lunivect::Ext` 分离（见 §8 **OQ-2**），保证仅使用 2D 专业控件的应用（如 `apps/binary-viewer`）零链接 3D 栈；
3. 四个开关置 `OFF` 时均须配备零链接正反证守卫（同 `Game2D`/`Media`）；
4. **稳定性标注**：Phase 6 新 API 在本 RFC 阶段统一标 `@stability experimental`，在 Phase R `TR-ADR-01`（`ADR-0023`）修订 `specs/1.0-stable-scope.md` 时统一评审转正并纳入 `specs/abi-1.0.json`。

### 1.4 句柄类型标签段（已登记至 `07-memory-and-lifetime.md` §1）

| 模块 | 预留区段 | 具体句柄类型标签 |
|---|---|---|
| **Render3D** | `0x90–0x9F` | `LNV_HANDLE_TAG_R3D_MESH = 0x91u`、`LNV_HANDLE_TAG_R3D_MATERIAL = 0x92u`、`LNV_HANDLE_TAG_R3D_ENV = 0x93u`、`LNV_HANDLE_TAG_R3D_SHADER = 0x94u`、`LNV_HANDLE_TAG_R3D_PARTICLE = 0x95u` |
| **Scene3D** | `0xA0–0xAF` | `LNV_HANDLE_TAG_S3D_NODE = 0xA1u`、`LNV_HANDLE_TAG_S3D_SKIN = 0xA2u`、`LNV_HANDLE_TAG_S3D_CLIP = 0xA3u`、`LNV_HANDLE_TAG_S3D_ASSET = 0xA4u` |

所有实体句柄均采用 64 位生成式句柄 `typedef struct LnvXxx { uint64_t id; } LnvXxx;`（`{0}` 恒无效；`destroy` 静默接受零值与失效句柄；操作失效句柄返回 `LNV_ERR_STALE_HANDLE`）。系统对象 `LnvRender3D *`、`LnvR3dFrame *`、`LnvScene3D *` 采用不透明指针。

### 1.5 坐标系、深度与颜色约定

1. **坐标系**：右手系、Y 向上、相机局部前向为 `-Z`，列主序 `LnvMat4`（复用 `include/lunivect/core/math.h`），默认长度单位米、角度单位弧度；
2. **反向 Z 与自动回退**：
   - 当设备具备 `LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE`（D3D11/D3D12/Vulkan/Metal、带 `clip_control` 的 GL）时，`Render3D` 默认启用**反向 Z**（NDC `z ∈ [0,1]`，近 `1.0`、远 `0.0`，深度比较 `GREATER_EQUAL`，支持无限远平面 `z_far == 0`）；
   - 当该能力位为 0（无扩展的 GLES 3.0 核心，见 `ADR-0020` §4.3）或显式设 `LNV_R3D_FLAG_FORCE_STANDARD_Z` 时，`Render3D` 自动切换至标准 Z（近 `0.0`、远 `1.0`，深度比较 `LESS_EQUAL`；若调用方传 `z_far == 0` 则按默认有限远平面 `10000.0f` 钳位）。调用方无需为 GLES 3.0 重写相机代码；
3. **线性 HDR 工作空间**：内部光照与混合在线性 HDR 空间完成（优先 `LNV_GPU_FORMAT_RGBA16_FLOAT`，若设备不支持该格式作 `RENDER_TARGET | BLENDABLE | FILTERABLE`——如无浮点扩展的 GLES 3.0——自动降级至 `RGBA8_UNORM` SDR 路径并通过 `LnvR3dCaps` 如实上报），经后处理色调映射写入目标纹理。

### 1.6 `RFC-0021` 结构体演进约定

本 RFC 所有描述符、选项、目标、能力、统计结构体均以 `uint32_t size;` 为首字段，并提供 `LNV_INLINE` 的 `lnv_*_init(void)` 辅助函数（内部使用 `= {0}` 清零，公共头不包含 `<string.h>`）。
- 输入描述符校验 `desc->size >= sizeof(T)`（转正 1.0 时冻结为 `LNV_*_SIZE_1_0`）；
- 输出查询结构体（`LnvR3dCaps`、`LnvR3dStats`、`LnvModelImportStats`）遵循 `RFC-0021` §4.2 第 ② 类规则：仅写入 `min(out->size, sizeof(T))` 字节并写回实际写入字节数，绝不越界写。

---

## 2. `Lunivect::Render3D`（`include/lunivect/render3d.h`）

### 2.1 系统对象、能力查询与统计

```c
typedef struct LnvRender3D LnvRender3D;
typedef struct LnvR3dFrame LnvR3dFrame;

typedef struct LnvR3dMesh           { uint64_t id; } LnvR3dMesh;
typedef struct LnvR3dMaterial       { uint64_t id; } LnvR3dMaterial;
typedef struct LnvR3dEnv            { uint64_t id; } LnvR3dEnv;
typedef struct LnvR3dShader         { uint64_t id; } LnvR3dShader;
typedef struct LnvR3dParticleSystem { uint64_t id; } LnvR3dParticleSystem;

typedef struct LnvR3dBounds {
    LnvVec3 min;
    LnvVec3 max;
} LnvR3dBounds;

#define LNV_R3D_MAX_JOINTS             256u
#define LNV_R3D_MAX_MORPH_TARGETS      8u
#define LNV_R3D_MAX_CSM_CASCADES       4u
#define LNV_R3D_MAX_FORWARD_LIGHTS     64u
#define LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE 256u
#define LNV_R3D_MAX_CUSTOM_TEXTURES    2u
#define LNV_R3D_MAX_PARTICLES          262144u /* GPU compute path ceiling */
#define LNV_R3D_MAX_PARTICLES_CPU      16384u  /* CPU fallback path ceiling (low-end / GLES 3.0) */

typedef uint32_t LnvR3dCreateFlags;
#define LNV_R3D_FLAG_DISABLE_HDR         0x01u /* force SDR intermediate target even when RGBA16F exists */
#define LNV_R3D_FLAG_FORCE_STANDARD_Z    0x02u /* disable reverse-Z even when DEPTH_CLIP_ZERO_TO_ONE exists */
#define LNV_R3D_FLAG_DISABLE_FORWARD_PLUS 0x04u /* always use classic Forward path */

typedef struct LnvR3dDesc {
    uint32_t size;                 /* = sizeof(LnvR3dDesc) */
    uint32_t default_msaa_samples; /* 0 -> 1; 1, 2, 4, or 8 (clamped to device support) */
    uint32_t shadow_map_size;      /* 0 -> 2048; power of two in 256..4096 */
    uint32_t max_draw_items;       /* 0 -> 65536; per-frame draw submission cap (hard cap 262144) */
    LnvR3dCreateFlags flags;
} LnvR3dDesc;

typedef struct LnvR3dCaps {
    uint32_t size;                 /* = sizeof(LnvR3dCaps); Class-2 prefix-written output */
    LnvGpuFormat hdr_format;       /* chosen scene color format (RGBA16_FLOAT or RGBA8_UNORM fallback) */
    LnvGpuFormat depth_format;     /* chosen depth format (D32_FLOAT / D32_FLOAT_S8_UINT / D24S8 / D16) */
    uint32_t max_msaa_samples;     /* max MSAA usable on hdr_format + depth_format */
    uint32_t max_lights_per_frame; /* 64 (Forward) or 1024 (Forward+ when compute available) */
    uint32_t max_joints_per_skin;  /* 256 */
    uint32_t max_morph_targets;    /* 8 */
    uint32_t max_particles_gpu;    /* up to LNV_R3D_MAX_PARTICLES (262144) when gpu_particles_compute; else 0 */
    uint32_t max_particles_cpu;    /* CPU fallback particle cap (e.g. LNV_R3D_MAX_PARTICLES_CPU = 16384) */
    bool reverse_z_active;
    bool hdr_active;
    bool csm_uses_texture_array;   /* true on 2D_ARRAY RT devices; false uses 2D atlas tile fallback */
    bool forward_plus_active;      /* true when COMPUTE + STORAGE_BUFFERS enabled */
    bool gpu_particles_compute;    /* true when compute particle simulation active */
    bool gpu_morph_storage;        /* true when VERTEX_STORAGE_BUFFERS used; false uses texture/fallback */
} LnvR3dCaps;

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

/**
 * Create a Render3D instance on `device`. Queries device capabilities/format features,
 * selects depth/HDR formats, creates built-in shaders, default 1x1 textures, and BRDF LUT.
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (no usable depth format),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_r3d`; destroy with lnv_r3d_destroy before `device`.
 * @thread owner thread of `device`
 * @stability experimental
 */
LNV_API LnvResult lnv_r3d_create(LnvGpuDevice *device, const LnvR3dDesc *desc, LnvRender3D **out_r3d);
LNV_API void      lnv_r3d_destroy(LnvRender3D *r3d);
LNV_API LnvResult lnv_r3d_caps(const LnvRender3D *r3d, LnvR3dCaps *out_caps);   /* @thread any-thread */
LNV_API LnvResult lnv_r3d_stats(const LnvRender3D *r3d, LnvR3dStats *out_stats); /* @thread owner thread */
```

深度格式按 `lnv_gpu_device_format_features` 自动选型顺序（依 `RFC-0022` §3.1）：主深度 `D32_FLOAT` → `D32_FLOAT_S8_UINT` → `D24_UNORM_S8_UINT` → `D16_UNORM`（需含 `LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL`，阴影贴图另需 `LNV_GPU_FORMAT_FEATURE_SAMPLED`；若均不可用则返回 `LNV_ERR_UNSUPPORTED`）。

### 2.2 网格、蒙皮与变形目标（`LnvR3dMesh`，Phase 6a / 6d）

```c
typedef uint32_t LnvR3dMeshFlags;
#define LNV_R3D_MESH_DYNAMIC         0x01u /* allow frequent lnv_r3d_mesh_update (e.g. voxel chunks) */
#define LNV_R3D_MESH_RETAIN_CPU_COPY 0x02u /* keep CPU shadow copy for automatic rebuild on device loss (OQ-4) */

typedef uint32_t LnvR3dIndexFormat;
#define LNV_R3D_INDEX_NONE   0u
#define LNV_R3D_INDEX_UINT16 1u
#define LNV_R3D_INDEX_UINT32 2u

typedef struct LnvR3dSubmesh {
    uint32_t index_offset;       /* in indices (or vertices when index_format == NONE) */
    uint32_t index_count;        /* must be > 0 */
    int32_t  vertex_offset;      /* added to index; must be 0 on devices without DRAW_BASE_VERTEX */
    LnvGpuTopology topology;     /* TRIANGLE_LIST, LINE_LIST, or POINT_LIST */
    LnvR3dBounds bounds;         /* local-space AABB; if min > max, auto-computed at creation */
} LnvR3dSubmesh;

typedef struct LnvR3dMorphTargetData {
    const LnvVec3 *position_deltas; /* required; length == vertex_count */
    const LnvVec3 *normal_deltas;   /* optional; length == vertex_count */
    const LnvVec3 *tangent_deltas;  /* optional; length == vertex_count */
} LnvR3dMorphTargetData;

typedef struct LnvR3dMeshDesc {
    uint32_t size;                         /* = sizeof(LnvR3dMeshDesc) */
    uint32_t vertex_count;                 /* 1 .. 8,000,000 */
    const LnvVec3  *positions;             /* required; length == vertex_count */
    const LnvVec3  *normals;               /* optional; NULL -> flat/up default */
    const LnvVec4  *tangents;              /* optional; xyz tangent, w = +/-1 handedness */
    const LnvVec2  *uv0;                   /* optional */
    const LnvVec2  *uv1;                   /* optional */
    const LnvColor8 *colors;               /* optional; RGBA8 vertex color (linearized in shader if sRGB or straight) */
    const uint16_t *joints;                /* optional; 4 * vertex_count (each < LNV_R3D_MAX_JOINTS) */
    const float    *weights;               /* optional; 4 * vertex_count (sum normalized; must pair with joints) */
    LnvR3dIndexFormat index_format;
    const void     *indices;               /* required iff index_format != NONE */
    uint32_t        index_count;           /* 0 iff index_format == NONE; <= 24,000,000 */
    const LnvR3dSubmesh *submeshes;        /* optional; NULL -> single TRIANGLE_LIST submesh covering all indices/vertices */
    uint32_t        submesh_count;         /* <= 1,024 */
    const LnvR3dMorphTargetData *morph_targets; /* optional; <= LNV_R3D_MAX_MORPH_TARGETS (8) */
    uint32_t        morph_target_count;
    LnvR3dMeshFlags flags;
    const char     *debug_name;            /* optional, copied */
} LnvR3dMeshDesc;

LNV_API LnvResult lnv_r3d_mesh_create(LnvRender3D *r3d, const LnvR3dMeshDesc *desc, LnvR3dMesh *out_mesh);
LNV_API LnvResult lnv_r3d_mesh_update(LnvRender3D *r3d, LnvR3dMesh mesh, const LnvR3dMeshDesc *desc);
LNV_API LnvResult lnv_r3d_mesh_bounds(const LnvRender3D *r3d, LnvR3dMesh mesh, LnvR3dBounds *out_bounds);
LNV_API void      lnv_r3d_mesh_destroy(LnvRender3D *r3d, LnvR3dMesh mesh);
```

关键跨后端设计（确保 GLES 3.0 零功能残废）：
- **GPU 骨骼蒙皮统一路径**：调用方传入标准 `LnvMat4` 关节矩阵（至多 256 个），`Render3D` 内部将其压缩为 3×4 仿射行矩阵（`float4[3]` = **48 B/关节**）。256 关节仅占 **`12,288 B ≤ 16,384 B`**（GLES 3.0 单 UBO 最低保证），因此**全部五后端均走纯 GPU 骨骼蒙皮**，无需 CPU 蒙皮回退；
- **变形目标（Morph Targets）**：具备 `LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS` 时顶点着色器读取只读 `STORAGE` 缓冲；无该能力的 GLES 3.0 设备将增量打包进 2D 浮点数据纹理经 `texelFetch` 采样，API 对上层完全透明；
- **`base_vertex` 安全**：当设备无 `LNV_GPU_FEATURE_DRAW_BASE_VERTEX`（GLES 3.0）且子网格传入 `vertex_offset != 0` 时，`lnv_r3d_mesh_create` 在内部将索引预加 `vertex_offset` 或为子网格拆分缓冲，避免触发 `draw_indexed` `LNV_ERR_UNSUPPORTED`。

### 2.3 材质（`LnvR3dMaterial`，Phase 6a / 6b / 6f）

```c
typedef uint32_t LnvR3dMaterialKind;
#define LNV_R3D_MATERIAL_PBR    0u /* glTF 2.0 metallic-roughness */
#define LNV_R3D_MATERIAL_UNLIT  1u /* KHR_materials_unlit */
#define LNV_R3D_MATERIAL_CUSTOM 2u /* user LnvR3dShader (render3d_custom.hlsli) */

typedef uint32_t LnvR3dAlphaMode;
#define LNV_R3D_ALPHA_OPAQUE 0u
#define LNV_R3D_ALPHA_MASK   1u /* discard if alpha < alpha_cutoff */
#define LNV_R3D_ALPHA_BLEND  2u /* sorted back-to-front, depth write off */

typedef struct LnvR3dUvTransform {
    LnvVec2 offset;
    LnvVec2 scale;    /* {0,0} treated as {1,1} */
    float   rotation; /* radians */
} LnvR3dUvTransform;

typedef struct LnvR3dTextureSlot {
    LnvGpuTexture     texture;   /* borrowed 2D SAMPLED texture; {0} = built-in default (white/flat-normal/black) */
    LnvGpuSampler     sampler;   /* borrowed; {0} = built-in linear-mipmap repeat sampler */
    uint32_t          uv_set;    /* 0 or 1 */
    LnvR3dUvTransform transform; /* KHR_texture_transform */
} LnvR3dTextureSlot;

typedef struct LnvR3dMaterialDesc {
    uint32_t           size;                  /* = sizeof(LnvR3dMaterialDesc) */
    LnvR3dMaterialKind kind;
    LnvR3dAlphaMode    alpha_mode;
    float              alpha_cutoff;          /* default 0.5f when MASK */
    bool               double_sided;
    bool               cast_shadows;          /* default true (init sets true) */
    bool               receive_shadows;       /* default true (init sets true) */

    /* PBR / Unlit parameters (linear space) */
    LnvColor           base_color_factor;     /* default {1,1,1,1} */
    float              metallic_factor;       /* default 1.0f (glTF 2.0) */
    float              roughness_factor;      /* default 1.0f (glTF 2.0) */
    LnvVec3            emissive_factor;       /* linear HDR; default {0,0,0} */
    float              normal_scale;          /* default 1.0f */
    float              occlusion_strength;    /* default 1.0f */

    LnvR3dTextureSlot  base_color_tex;        /* sRGB texture recommended (RGBA8_SRGB) */
    LnvR3dTextureSlot  metallic_roughness_tex;/* linear: G = roughness, B = metallic (glTF 2.0) */
    LnvR3dTextureSlot  normal_tex;            /* linear tangent-space XYZ */
    LnvR3dTextureSlot  occlusion_tex;         /* linear R channel */
    LnvR3dTextureSlot  emissive_tex;          /* sRGB or HDR */

    /* Custom shader parameters (used when kind == LNV_R3D_MATERIAL_CUSTOM) */
    LnvR3dShader       custom_shader;
    const void        *custom_uniforms;       /* copied; size <= LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE */
    uint32_t           custom_uniform_size;
    LnvR3dTextureSlot  custom_textures[LNV_R3D_MAX_CUSTOM_TEXTURES];
    const char        *debug_name;            /* optional, copied */
} LnvR3dMaterialDesc;

LNV_API LnvResult lnv_r3d_material_create(LnvRender3D *r3d, const LnvR3dMaterialDesc *desc, LnvR3dMaterial *out_mat);
LNV_API LnvResult lnv_r3d_material_update(LnvRender3D *r3d, LnvR3dMaterial mat, const LnvR3dMaterialDesc *desc);
LNV_API void      lnv_r3d_material_destroy(LnvRender3D *r3d, LnvR3dMaterial mat);
```

纹理借用契约：`LnvR3dTextureSlot::texture` 与 `sampler` 为**借用句柄**（`07-memory-and-lifetime.md` §2 第 4 条）。销毁底层 GPU 纹理前，调用方应先更新或销毁引用该纹理的材质；若提交帧时检测到已销毁纹理，帧录制返回 `LNV_ERR_STALE_HANDLE`，绝不 UAF。

### 2.4 相机、光源、环境 IBL、阴影与后处理（Phase 6a / 6b / 6c / 6e）

```c
typedef uint32_t LnvR3dProjectionKind;
#define LNV_R3D_PROJ_PERSPECTIVE  0u
#define LNV_R3D_PROJ_ORTHOGRAPHIC 1u

typedef struct LnvR3dCamera {
    uint32_t            size;          /* = sizeof(LnvR3dCamera) */
    LnvR3dProjectionKind projection;
    LnvMat4             view;          /* world -> camera (right-handed, -Z forward) */
    float               fov_y_rad;     /* perspective vertical FOV in (0, pi); default ~pi/3 */
    float               aspect;        /* width / height; 0 = auto from target viewport */
    float               ortho_width;   /* orthographic width in world units */
    float               ortho_height;  /* orthographic height in world units; 0 = ortho_width / aspect */
    float               z_near;        /* > 0 for perspective */
    float               z_far;         /* > z_near, or 0 for infinite reverse-Z (auto-clamped on standard-Z) */
} LnvR3dCamera;

LNV_API LnvMat4 lnv_r3d_mat4_look_at(LnvVec3 eye, LnvVec3 target, LnvVec3 up); /* @thread any-thread */

typedef uint32_t LnvR3dLightKind;
#define LNV_R3D_LIGHT_DIRECTIONAL 0u
#define LNV_R3D_LIGHT_POINT       1u
#define LNV_R3D_LIGHT_SPOT        2u

typedef struct LnvR3dLight {
    uint32_t        size;             /* = sizeof(LnvR3dLight) */
    LnvR3dLightKind kind;
    LnvVec3         position;         /* world space (POINT / SPOT) */
    LnvVec3         direction;        /* normalized world direction light shines toward (DIRECTIONAL / SPOT) */
    LnvVec3         color;            /* linear RGB >= 0 */
    float           intensity;        /* lux (DIRECTIONAL) or candela (POINT / SPOT), per KHR_lights_punctual */
    float           range;            /* > 0 attenuation cutoff; 0 = unbounded */
    float           inner_cone_rad;   /* SPOT: [0, outer_cone_rad] */
    float           outer_cone_rad;   /* SPOT: (0, pi/2] */
    bool            cast_shadows;     /* 1.0: primary directional light casts CSM shadows */
} LnvR3dLight;

/* Environment / IBL */
typedef struct LnvR3dEnvDesc {
    uint32_t size;             /* = sizeof(LnvR3dEnvDesc) */
    uint32_t cubemap_size;     /* 0 -> 256; power of two in 64..1024 */
    uint32_t prefilter_size;   /* 0 -> 128; power of two in 32..512 */
    const char *debug_name;
} LnvR3dEnvDesc;

typedef struct LnvR3dProceduralSkyDesc {
    uint32_t size;             /* = sizeof(LnvR3dProceduralSkyDesc) */
    LnvVec3  sun_direction;    /* normalized direction toward sun */
    LnvVec3  zenith_color;     /* linear RGB */
    LnvVec3  horizon_color;    /* linear RGB */
    LnvVec3  ground_color;     /* linear RGB */
    float    sun_intensity;
    uint32_t cubemap_size;     /* 0 -> 256 */
} LnvR3dProceduralSkyDesc;

LNV_API LnvResult lnv_r3d_env_create_from_equirect(LnvRender3D *r3d, LnvGpuTexture equirect_2d,
                                                   const LnvR3dEnvDesc *desc, LnvR3dEnv *out_env);
LNV_API LnvResult lnv_r3d_env_create_from_cubemap(LnvRender3D *r3d, LnvGpuTexture cubemap,
                                                  const LnvR3dEnvDesc *desc, LnvR3dEnv *out_env);
LNV_API LnvResult lnv_r3d_env_create_procedural_sky(LnvRender3D *r3d, const LnvR3dProceduralSkyDesc *desc,
                                                    LnvR3dEnv *out_env);
LNV_API void      lnv_r3d_env_destroy(LnvRender3D *r3d, LnvR3dEnv env);

/* Shadows & Post-processing */
typedef struct LnvR3dShadowConfig {
    uint32_t size;          /* = sizeof(LnvR3dShadowConfig) */
    uint32_t cascade_count; /* 0 -> 3; 1..LNV_R3D_MAX_CSM_CASCADES (4) */
    float    max_distance;  /* world units; 0 -> 100.0f */
    float    split_lambda;  /* practical split blend in [0, 1]; default 0.75f */
    float    depth_bias;    /* default 0.0005f */
    float    normal_bias;   /* default 0.02f */
    float    pcf_radius;    /* texels; default 1.5f */
} LnvR3dShadowConfig;

typedef uint32_t LnvR3dToneMap;
#define LNV_R3D_TONEMAP_NONE    0u /* clamp linear->sRGB only */
#define LNV_R3D_TONEMAP_NEUTRAL 1u /* Khronos PBR Neutral (recommended default, OQ-1) */
#define LNV_R3D_TONEMAP_ACES    2u /* fitted ACES filmic */
#define LNV_R3D_TONEMAP_AGX     3u /* AgX punchy/default */

typedef uint32_t LnvR3dAntiAlias;
#define LNV_R3D_AA_NONE 0u
#define LNV_R3D_AA_FXAA 1u
#define LNV_R3D_AA_SMAA 2u

typedef uint32_t LnvR3dFogMode;
#define LNV_R3D_FOG_NONE   0u
#define LNV_R3D_FOG_LINEAR 1u
#define LNV_R3D_FOG_EXP    2u
#define LNV_R3D_FOG_EXP2   3u

typedef struct LnvR3dPostProcess {
    uint32_t       size;            /* = sizeof(LnvR3dPostProcess) */
    LnvR3dToneMap  tone_map;
    float          exposure;        /* linear multiplier; <= 0 -> 1.0f */
    LnvR3dAntiAlias anti_alias;
    bool           bloom_enabled;
    float          bloom_threshold; /* linear HDR; default 1.0f */
    float          bloom_intensity; /* default 0.15f */
    float          bloom_radius;    /* filter radius; default 1.0f */
    /* Color grading */
    float          saturation;      /* 1.0 = neutral */
    float          contrast;        /* 1.0 = neutral */
    LnvVec3        tint;            /* linear multiplier; {0,0,0} -> {1,1,1} */
    /* Distance fog (e.g. voxel worlds) */
    LnvR3dFogMode  fog_mode;
    LnvVec3        fog_color;       /* linear RGB */
    float          fog_start;       /* LINEAR */
    float          fog_end;         /* LINEAR */
    float          fog_density;     /* EXP / EXP2 */
} LnvR3dPostProcess;
```

### 2.5 帧录制与提交（粘滞错误语义，对齐 `LnvCanvas`）

```c
typedef struct LnvR3dTarget {
    uint32_t           size;           /* = sizeof(LnvR3dTarget) */
    LnvGpuTexture      color_texture;  /* RENDER_TARGET; RGBA8/BGRA8 (UNORM or _SRGB) or RGBA16_FLOAT */
    LnvRect            viewport_px;    /* physical pixels; w==0||h==0 -> full texture (used by direct mode) */
    LnvGpuLoadOp       load;           /* CLEAR or LOAD */
    LnvColor           clear_color;    /* linear RGBA */
    uint32_t           msaa_samples;   /* 0 -> LnvR3dDesc::default_msaa_samples */
    int64_t            time_ns;        /* elapsed ns passed to custom 3D shaders */
    LnvR3dEnv          env;            /* {0} = neutral ambient fallback */
    float              env_intensity;  /* <= 0 -> 1.0f when env valid */
    bool               draw_skybox;
    LnvR3dShadowConfig shadows;        /* zeroed -> defaults */
    LnvR3dPostProcess  post;           /* zeroed -> defaults */
} LnvR3dTarget;

typedef struct LnvR3dInstance {
    LnvMat4  world;
    LnvColor tint;    /* linear multiplier; {0,0,0,0} -> {1,1,1,1} */
    uint32_t user_id; /* optional picking / debug tag */
    uint32_t pad_;
} LnvR3dInstance;

LNV_API LnvResult lnv_r3d_begin(LnvRender3D *r3d, const LnvR3dTarget *target, const LnvR3dCamera *camera,
                                LnvR3dFrame **out_frame);
LNV_API LnvResult lnv_r3d_end(LnvRender3D *r3d, LnvR3dFrame *frame, LnvGpuCommandBuffer *cmd);
LNV_API LnvResult lnv_r3d_frame_error(const LnvR3dFrame *frame);

/* Recording calls: return void and set sticky error on `frame` (queried via lnv_r3d_frame_error / lnv_r3d_end). */
LNV_API void lnv_r3d_frame_add_light(LnvR3dFrame *frame, const LnvR3dLight *light);
LNV_API void lnv_r3d_frame_draw_mesh(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                                     LnvR3dMaterial mat, const LnvMat4 *world_matrix);
LNV_API void lnv_r3d_frame_draw_mesh_instanced(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                                               LnvR3dMaterial mat, const LnvR3dInstance *instances, uint32_t count);
LNV_API void lnv_r3d_frame_draw_mesh_skinned(LnvR3dFrame *frame, LnvR3dMesh mesh, uint32_t submesh_index,
                                             LnvR3dMaterial mat, const LnvMat4 *world_matrix,
                                             const LnvMat4 *joint_matrices, uint32_t joint_count,
                                             const float *morph_weights, uint32_t morph_count);
LNV_API void lnv_r3d_frame_draw_particles(LnvR3dFrame *frame, LnvR3dParticleSystem particles,
                                          const LnvMat4 *world_matrix);
```

执行管线与稳态零分配：
- `lnv_r3d_begin` → 全部录制调用使用预分配帧 Arena（稳态帧 0 次堆分配）；
- `lnv_r3d_end` 执行：① 视锥剔除（按世界包围盒）；② 不透明物体按 `(material, mesh, front-to-back)` 排序并自动合批实例化；③ 透明物体按 `back-to-front` 排序；④ 若存在投射阴影的方向光则录制 CSM 阴影通道（`2D_ARRAY` 渲染目标或无此能力时的 2D 图集分块）；⑤ 录制主 HDR 通道（MSAA 自动 Resolve）；⑥ 录制 Bloom / 色调映射 / 色彩分级 / FXAA 或 SMAA 到 `target->color_texture`（`viewport_px` 子矩形）。若 `cmd == NULL` 则内部获取并提交命令缓冲，否则录制到调用方 `cmd`（处于通道外）。

### 2.6 3D 粒子系统（`LnvR3dParticleSystem`，Phase 6e）

```c
typedef uint32_t LnvR3dParticleBlend;
#define LNV_R3D_PARTICLE_BLEND_ALPHA    0u
#define LNV_R3D_PARTICLE_BLEND_ADDITIVE 1u

typedef struct LnvR3dParticleDesc {
    uint32_t            size;           /* = sizeof(LnvR3dParticleDesc) */
    uint32_t            max_particles;  /* 1 .. active path cap (max_particles_gpu if compute active, else max_particles_cpu); exceeding returns LNV_ERR_LIMIT_EXCEEDED */
    LnvGpuTexture       sprite_texture; /* borrowed 2D SAMPLED texture; {0} = soft circle */
    LnvGpuSampler       sampler;        /* borrowed; {0} = default linear clamp */
    LnvR3dParticleBlend blend;
    float               emit_rate;      /* particles / second */
    float               lifetime_min;   /* seconds > 0 */
    float               lifetime_max;
    float               size_start;     /* world units */
    float               size_end;
    LnvColor            color_start;    /* linear HDR RGBA */
    LnvColor            color_end;
    LnvVec3             gravity;
    LnvVec3             initial_velocity_min;
    LnvVec3             initial_velocity_max;
    bool                prefer_gpu_compute; /* uses compute when COMPUTE + STORAGE_BUFFERS exist; else CPU instanced */
    const char         *debug_name;
} LnvR3dParticleDesc;

LNV_API LnvResult lnv_r3d_particles_create(LnvRender3D *r3d, const LnvR3dParticleDesc *desc,
                                           LnvR3dParticleSystem *out_ps);
LNV_API LnvResult lnv_r3d_particles_step(LnvRender3D *r3d, LnvR3dParticleSystem ps, float dt_sec);
LNV_API LnvResult lnv_r3d_particles_burst(LnvRender3D *r3d, LnvR3dParticleSystem ps, uint32_t count);
LNV_API void      lnv_r3d_particles_destroy(LnvRender3D *r3d, LnvR3dParticleSystem ps);
```

当设备具备 `LNV_GPU_FEATURE_COMPUTE && LNV_GPU_FEATURE_STORAGE_BUFFERS` 且 `prefer_gpu_compute == true` 时走计算着色器模拟 + 实例化公告牌绘制（上限为 `LnvR3dCaps::max_particles_gpu`，最高 `262,144`）；无计算能力的设备（如 GLES 3.0）或 `prefer_gpu_compute == false` 时透明回退至 CPU 步进 + 实例化上传绘制（上限为 `LnvR3dCaps::max_particles_cpu`，默认 `16,384`），`lnv_r3d_particles_create` 收到超出当前路径上限的 `max_particles` 时返回 `LNV_ERR_LIMIT_EXCEEDED`。两条路径**效果等价，上限按 `LnvR3dCaps`**：CPU 与 GPU 共用相同的按槽位整数哈希随机数（每帧有粒子生成时种子推进一次），且 GPU 路径按"生成之后又经过的 `dt`"最多分 8 组记录新粒子批次（`burst → step`、`step → burst`、`emit_rate`、`burst → step → burst → step` 均与 CPU 顺序一致）；若同一帧内调用 `step()` 超过 7 次导致超过 8 组，最早的两组会合并并取较大 `dt_after`，此时新粒子的同帧积分仅为近似；此外当 `gravity != 0` 且同一帧内多次调用 `step()` 时，GPU 会把各组累加后的 `dt_after` 合并为单次半隐式欧拉积分（与 CPU 分步积分相差 `g·dt1·dt2` 量级，每帧单次 `step()` 时完全一致）（KI-298）。

### 2.7 3D 自定义着色器契约（`include/lunivect/shaders/render3d_custom.hlsli`，Phase 6f）

与 `Render2D` 自定义着色器（`RFC-0007` §7、`include/lunivect/shaders/render2d_custom.hlsli`）同构，复用 `tools/shaderc/shaderc.py`（新增 `--render3d-custom` 模式），输出 DXBC / DXIL / SPIR-V / MSL / GLSL ES 300 / GLSL 330：

```c
typedef uint32_t LnvR3dShaderMode;
#define LNV_R3D_SHADER_SURFACE_PBR 0u /* user implements LnvR3dSurface lnv_r3d_surface(LnvR3dFragInput i) */
#define LNV_R3D_SHADER_UNLIT       1u /* user implements float4 lnv_r3d_unlit(LnvR3dFragInput i) */

typedef struct LnvR3dShaderDesc {
    uint32_t               size;           /* = sizeof(LnvR3dShaderDesc) */
    LnvR3dShaderMode       mode;
    const LnvGpuShaderDesc *fragment;      /* one entry per shader format; device's format is selected */
    uint32_t               fragment_count;
    uint32_t               uniform_size;   /* <= LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE (256) */
    const char            *debug_name;
} LnvR3dShaderDesc;

LNV_API LnvResult lnv_r3d_shader_create(LnvRender3D *r3d, const LnvR3dShaderDesc *desc, LnvR3dShader *out_shader);
LNV_API void      lnv_r3d_shader_destroy(LnvRender3D *r3d, LnvR3dShader shader);
```

HLSL 模板契约（`include/lunivect/shaders/render3d_custom.hlsli`）：
- 提供 `LnvR3dFragInput`（`world_pos`, `world_normal`, `world_tangent`, `uv0`, `uv1`, `vertex_color`, `view_dir`, `time`）、`LnvR3dSurface`（`base_color`, `metallic`, `roughness`, `emissive`, `normal_world`, `occlusion`, `alpha`）；
- 用户可选声明 `cbuffer LnvR3dCustomUniforms : register(b3)`（≤ 256 B，经 `shaderc.py` 校验跨后端布局一致性）并采样预声明的 `lnv_r3d_tex0` + `lnv_r3d_sampler`（`s0`）以及 `lnv_r3d_tex1` + `lnv_r3d_sampler1`（`s1`）；
- 模板自动完成 PBR 光照、IBL、CSM 阴影、距离雾与 HDR 输出，用户着色器天然兼容反向 Z、MSAA 与全部五后端。

### 2.8 内置 3D 着色器资源预算（对照 GLES 3.0 核心下限）

按 `RFC-0022` B-05 与 `ADR-0020` §5，Render3D 全部内置与自定义着色器必须满足 GLES 3.0 最低保证（单 UBO ≤ `16,384 B`、每阶段 UBO ≤ `12`、片元合并采样器 ≤ `16`）：

| 阶段 | UBO 列表（上限 12） | 单 UBO 上限（16,384 B） | 合并采样器数（上限 16） |
|---|---|---|---|
| 顶点阶段（标准/蒙皮/实例化） | `FrameUBO` (~512 B) + `ObjectUBO` (~256 B) + `SkinUBO` (`256×48 = 12,288 B`) + `MorphWeightsUBO` (64 B) → **4 个** | 最大 `12,288 B` | 0（GLES3 变形目标回退时 +1 纹理） |
| 片元阶段（PBR / 自定义表面） | `FrameUBO` (~512 B) + `MaterialUBO` (~512 B) + `LightUBO` (`64×64 = 4,096 B`) + `CustomUBO` (≤ 256 B) → **4 个** | 最大 `4,096 B` | 5 张 PBR 贴图（或 2 张自定义）+ 1 CSM + 3 IBL（irradiance/prefilter/BRDF LUT）= **9 个** |
| 后处理（Bloom / ToneMap / FXAA） | `PostUBO` (~256 B) → **1 个** | `256 B` | ≤ **3 个** |

---

## 3. `Lunivect::Scene3D`（`include/lunivect/scene3d.h`）

### 3.1 系统对象、节点池与层次变换

```c
typedef struct LnvScene3D LnvScene3D;

typedef struct LnvS3dNode  { uint64_t id; } LnvS3dNode;
typedef struct LnvS3dSkin  { uint64_t id; } LnvS3dSkin;
typedef struct LnvS3dClip  { uint64_t id; } LnvS3dClip;
typedef struct LnvS3dAsset { uint64_t id; } LnvS3dAsset;

#define LNV_S3D_MAX_NODES          65536u
#define LNV_S3D_MAX_HIERARCHY_DEPTH 128u

typedef struct LnvS3dDesc {
    uint32_t size;          /* = sizeof(LnvS3dDesc) */
    uint32_t initial_nodes; /* 0 -> 256; pre-reserved pool capacity */
    uint32_t max_nodes;     /* 0 -> LNV_S3D_MAX_NODES (65536) */
} LnvS3dDesc;

typedef struct LnvS3dTransform {
    LnvVec3 translation;
    LnvQuat rotation;       /* unit quaternion; zero treated as identity */
    LnvVec3 scale;          /* {1,1,1} default */
} LnvS3dTransform;

LNV_API LnvResult lnv_s3d_create(LnvRender3D *r3d, const LnvS3dDesc *desc, LnvScene3D **out_scene);
LNV_API void      lnv_s3d_destroy(LnvScene3D *scene);

/* Node hierarchy (cycle & depth > 128 rejected with LNV_ERR_INVALID_ARGUMENT / LNV_ERR_LIMIT_EXCEEDED) */
LNV_API LnvResult lnv_s3d_node_create(LnvScene3D *scene, LnvS3dNode parent_or_zero, const char *name,
                                      LnvS3dNode *out_node);
LNV_API void      lnv_s3d_node_destroy(LnvScene3D *scene, LnvS3dNode node); /* destroys subtree recursively */
LNV_API LnvResult lnv_s3d_node_set_parent(LnvScene3D *scene, LnvS3dNode node, LnvS3dNode new_parent_or_zero);
LNV_API LnvResult lnv_s3d_node_set_trs(LnvScene3D *scene, LnvS3dNode node, const LnvS3dTransform *trs);
LNV_API LnvResult lnv_s3d_node_get_trs(const LnvScene3D *scene, LnvS3dNode node, LnvS3dTransform *out_trs);
LNV_API LnvResult lnv_s3d_node_get_world_matrix(LnvScene3D *scene, LnvS3dNode node, LnvMat4 *out_world);
LNV_API LnvResult lnv_s3d_node_set_visible(LnvScene3D *scene, LnvS3dNode node, bool visible);
LNV_API LnvResult lnv_s3d_node_find_by_name(const LnvScene3D *scene, const char *name, LnvS3dNode *out_node);
```

变换批量计算：修改任一节点 TRS 或父子关系仅标脏子树，在 `lnv_s3d_update` 或 `lnv_s3d_submit` 阶段按拓扑深度一次性批量重算世界矩阵（稳态零堆分配）。

### 3.2 节点组件与骨骼蒙皮（`LnvS3dSkin`）

```c
LNV_API LnvResult lnv_s3d_node_set_mesh(LnvScene3D *scene, LnvS3dNode node, LnvR3dMesh mesh,
                                        const LnvR3dMaterial *submesh_materials, uint32_t material_count);
LNV_API LnvResult lnv_s3d_node_set_skin(LnvScene3D *scene, LnvS3dNode node, LnvS3dSkin skin_or_zero);
LNV_API LnvResult lnv_s3d_node_set_morph_weights(LnvScene3D *scene, LnvS3dNode node,
                                                 const float *weights, uint32_t count);
LNV_API LnvResult lnv_s3d_node_set_camera(LnvScene3D *scene, LnvS3dNode node, const LnvR3dCamera *camera_or_null);
LNV_API LnvResult lnv_s3d_node_set_light(LnvScene3D *scene, LnvS3dNode node, const LnvR3dLight *light_or_null);

typedef struct LnvS3dSkinDesc {
    uint32_t         size;                  /* = sizeof(LnvS3dSkinDesc) */
    const LnvS3dNode *joints;               /* required; 1 .. LNV_R3D_MAX_JOINTS (256) */
    const LnvMat4    *inverse_bind_matrices;/* optional; NULL -> identity per joint */
    uint32_t          joint_count;
    LnvS3dNode        skeleton_root;        /* optional {0} */
} LnvS3dSkinDesc;

LNV_API LnvResult lnv_s3d_skin_create(LnvScene3D *scene, const LnvS3dSkinDesc *desc, LnvS3dSkin *out_skin);
LNV_API void      lnv_s3d_skin_destroy(LnvScene3D *scene, LnvS3dSkin skin);
```

### 3.3 3D 动画片段与 `Lunivect::Animation` 集成（`LnvS3dClip`，见 §8 OQ-3）

`Lunivect::Animation` 的 1.0 已冻结联合体 `LnvAnimValue` 不含 `LnvQuat` 球面插值、glTF `CUBICSPLINE` Hermite 切线与多路变形权重，且 `LNV_ANIM_MAX_KEYFRAMES = 1024`。为避免破坏既有 ABI，`Scene3D` 提供 `LnvS3dClip` 并直接复用 `Lunivect::Animation` 的时钟类型（`LnvAnimClock`）、方向（`LnvAnimDirection`）、填充模式（`LnvAnimFillMode`）与缓动（`LnvEasing`，用于片段过渡混合）：

```c
typedef uint32_t LnvS3dAnimPath;
#define LNV_S3D_ANIM_TRANSLATION 0u /* float[3] */
#define LNV_S3D_ANIM_ROTATION    1u /* float[4] xyzw unit quaternion (slerp) */
#define LNV_S3D_ANIM_SCALE       2u /* float[3] */
#define LNV_S3D_ANIM_WEIGHTS     3u /* float[morph_count] (<= LNV_R3D_MAX_MORPH_TARGETS) */

typedef uint32_t LnvS3dAnimInterp;
#define LNV_S3D_INTERP_LINEAR      0u
#define LNV_S3D_INTERP_STEP        1u
#define LNV_S3D_INTERP_CUBICSPLINE 2u /* glTF 2.0: [in_tangent, value, out_tangent] per keyframe */

typedef struct LnvS3dAnimChannelDesc {
    LnvS3dNode      target_node;
    LnvS3dAnimPath  path;
    LnvS3dAnimInterp interpolation;
    const float    *times_sec;      /* monotonically non-decreasing, length == keyframe_count */
    const float    *values;         /* packed floats; stride = components * (CUBICSPLINE ? 3 : 1) */
    uint32_t        keyframe_count; /* >= 1 */
    uint32_t        morph_count;    /* used only when path == WEIGHTS; 1..8 */
} LnvS3dAnimChannelDesc;

typedef struct LnvS3dClipDesc {
    uint32_t                    size;          /* = sizeof(LnvS3dClipDesc) */
    const char                 *name;          /* optional, copied */
    const LnvS3dAnimChannelDesc *channels;
    uint32_t                    channel_count; /* <= 16,384 */
} LnvS3dClipDesc;

typedef struct LnvS3dClipPlayDesc {
    uint32_t         size;       /* = sizeof(LnvS3dClipPlayDesc) */
    LnvAnimClock     clock;      /* UI / CONTENT / SIMULATION / MANUAL */
    LnvAnimDirection direction;
    LnvAnimFillMode  fill_mode;
    float            speed;      /* 0 -> 1.0f */
    float            weight;     /* blend weight in [0,1]; <= 0 -> 1.0f */
    bool             loop;
} LnvS3dClipPlayDesc;

LNV_API LnvResult lnv_s3d_clip_create(LnvScene3D *scene, const LnvS3dClipDesc *desc, LnvS3dClip *out_clip);
LNV_API void      lnv_s3d_clip_destroy(LnvScene3D *scene, LnvS3dClip clip);
LNV_API LnvResult lnv_s3d_clip_duration(const LnvScene3D *scene, LnvS3dClip clip, double *out_duration_sec);
LNV_API LnvResult lnv_s3d_clip_play(LnvScene3D *scene, LnvS3dClip clip, const LnvS3dClipPlayDesc *desc);
LNV_API LnvResult lnv_s3d_clip_stop(LnvScene3D *scene, LnvS3dClip clip);
LNV_API LnvResult lnv_s3d_clip_sample(LnvScene3D *scene, LnvS3dClip clip, double time_sec, float blend_weight);
```

### 3.4 场景步进、渲染提交与批量资源归属（`LnvS3dAsset`）

```c
LNV_API LnvResult lnv_s3d_update(LnvScene3D *scene, double dt_sec);
LNV_API LnvResult lnv_s3d_update_clock(LnvScene3D *scene, LnvAnimClock clock, int64_t time_ns);
LNV_API LnvResult lnv_s3d_submit(LnvScene3D *scene, LnvR3dFrame *frame);
LNV_API LnvResult lnv_s3d_render(LnvScene3D *scene, const LnvR3dTarget *target, LnvS3dNode camera_node_or_zero,
                                 const LnvR3dCamera *override_camera, LnvGpuCommandBuffer *cmd);

/* Asset bundle handle (returned by ModelImport) for one-call scene + GPU resource cleanup */
LNV_API LnvResult lnv_s3d_asset_root(const LnvScene3D *scene, LnvS3dAsset asset, LnvS3dNode *out_root);
LNV_API LnvResult lnv_s3d_asset_bounds(LnvScene3D *scene, LnvS3dAsset asset, LnvR3dBounds *out_world_bounds);
LNV_API LnvResult lnv_s3d_asset_clip_count(const LnvScene3D *scene, LnvS3dAsset asset, uint32_t *out_count);
LNV_API LnvResult lnv_s3d_asset_clip_at(const LnvScene3D *scene, LnvS3dAsset asset, uint32_t index, LnvS3dClip *out_clip);
LNV_API void      lnv_s3d_asset_destroy(LnvScene3D *scene, LnvS3dAsset asset);
```

`lnv_s3d_asset_destroy` 按严格逆序释放该模型导入过程中创建的全部节点、皮肤、动画片段、材质、网格与 GPU 纹理/采样器，确保卸载模型零泄漏。

---

## 4. `Lunivect::Ext::ModelImport`（`include/lunivect/ext/model_import.h`）

严格遵循 `ADR-0022`（含 Claude 2026-12-15 定案：模块名 `Lunivect::Ext::ModelImport`、目录 `src/ext/model_import/`、开关 `LNV_ENABLE_MODEL_IMPORT`、`modules.json` 键 `ext_model_import`、fuzz 目标 `fuzz_gltf` / `fuzz_obj`）：

```c
typedef struct LnvModelImportOptions {
    uint32_t size;                    /* = sizeof(LnvModelImportOptions) */
    bool     allow_external_files;    /* default false (ADR-0022 OQ-3); never reads outside `fs` sandbox */
    bool     decode_textures;         /* default true when Lunivect::Image linked; ignored if Image disabled */
    bool     generate_missing_normals;/* default true */
    bool     generate_missing_tangents;/* default true when normal map used */
    bool     retain_mesh_cpu_copy;    /* sets LNV_R3D_MESH_RETAIN_CPU_COPY on imported meshes */
    LnvS3dNode parent_node;           /* optional parent in scene; {0} = scene root */

    /* Tightenable security limits (0 = ADR-0022 §5.1 default; > ADR-0022 hard ceiling -> LNV_ERR_INVALID_ARGUMENT) */
    uint64_t max_file_bytes;          /* default 64 MiB, ceiling 256 MiB */
    uint64_t max_memory_budget_bytes; /* default 256 MiB, ceiling 512 MiB */
    uint32_t max_vertices;            /* default 4,000,000, ceiling 8,000,000 */
    uint32_t max_indices;             /* default 12,000,000, ceiling 24,000,000 */
    uint32_t max_nodes;               /* default/ceiling 65,536 */
    uint32_t max_depth;               /* default/ceiling 128 */
    uint32_t max_meshes;              /* default/ceiling 16,384 */
    uint32_t max_materials;           /* default/ceiling 4,096 */
    uint32_t max_textures;            /* default/ceiling 4,096 */
} LnvModelImportOptions;

typedef struct LnvModelImportStats {
    uint32_t size; /* = sizeof(LnvModelImportStats) */
    uint32_t nodes_created;
    uint32_t meshes_created;
    uint32_t materials_created;
    uint32_t textures_created;
    uint32_t textures_skipped_no_image; /* non-zero when Lunivect::Image not linked or decode_textures=false */
    uint32_t skins_created;
    uint32_t clips_created;
    uint32_t vertices_total;
    uint32_t triangles_total;
} LnvModelImportStats;

/* glTF 2.0 (.gltf / .glb) */
LNV_API LnvResult lnv_model_import_gltf_memory(LnvScene3D *scene, const void *data, size_t byte_len,
                                               const LnvFileSystem *external_fs, const char *base_dir,
                                               const LnvModelImportOptions *opts,
                                               LnvS3dAsset *out_asset, LnvModelImportStats *out_stats);
LNV_API LnvResult lnv_model_import_gltf_fs(LnvScene3D *scene, const LnvFileSystem *fs, const char *path,
                                           const LnvModelImportOptions *opts,
                                           LnvS3dAsset *out_asset, LnvModelImportStats *out_stats);

/* Wavefront OBJ (+ optional MTL) */
LNV_API LnvResult lnv_model_import_obj_memory(LnvScene3D *scene, const void *data, size_t byte_len,
                                              const LnvFileSystem *external_fs, const char *base_dir,
                                              const LnvModelImportOptions *opts,
                                              LnvS3dAsset *out_asset, LnvModelImportStats *out_stats);
LNV_API LnvResult lnv_model_import_obj_fs(LnvScene3D *scene, const LnvFileSystem *fs, const char *path,
                                          const LnvModelImportOptions *opts,
                                          LnvS3dAsset *out_asset, LnvModelImportStats *out_stats);

/* Format-detecting convenience wrapper (GLB magic / JSON glTF / OBJ) */
LNV_API LnvResult lnv_model_import_fs(LnvScene3D *scene, const LnvFileSystem *fs, const char *path,
                                      const LnvModelImportOptions *opts,
                                      LnvS3dAsset *out_asset, LnvModelImportStats *out_stats);
```

核心契约：
1. **原子失败回滚**：导入过程中任何校验、上限、内存或 GPU 上传失败，导入器必须在返回错误前销毁所有已创建的节点、皮肤、片段、网格、材质与 GPU 纹理，`*out_asset` 置 `{0}`，场景状态保持调用前不变；
2. **可选 `Lunivect::Image` 行为**：未链接 `Image` 或 `decode_textures == false` 时，导入器不报错、跳过纹理像素解码（材质使用 `base_color_factor` 与默认白贴图），并将跳过计数写入 `out_stats->textures_skipped_no_image`；
3. **沙盒与协议安全**：强制执行 `ADR-0022` §5.2 全部规则（外部文件默认禁读；百分号解码后二次 `lnv_path_normalize` 拒载 `..`/盘符/UNC/NUL/Windows 设备名；拒载 `http://`/`https://`/`file://`；未知 `extensionsRequired` 返回 `LNV_ERR_UNSUPPORTED`；OBJ 浮点数强制走 `lnv_parse_f64`）。

---

## 5. `Lunivect::Ext::Viewport3D`（`include/lunivect/ext/viewport3d.h`）

> **2026-12-29 修订**（架构师，`T6-VAL-01`）。原文是 12 月中旬写的，按“只做地基、不臃肿”收窄：删掉 `direct`、`budgeted`（和 `maxGpuBudgetMs`、`budget_ms`）与 `fps` 控制器；默认从每帧都画改成**场景没变就不画**；删掉 `lnv_viewport3d_prepare_all`，应用不用在自己的循环里多叫一个函数。本节以下是新的全文。

一个和别的控件一样用的 3D 视图：放进布局，绑上一个 `LnvScene3D`，就能看、能转。它把场景画到一张离屏纹理，再像图片一样画进界面，所以裁剪、圆角、透明度、图层、动画、浮动窗口都不用另做。

### 5.1 模块、控件、属性

- CMake 目标 **`Lunivect::Ext::Viewport3D`**（`src/ext/viewport3d/`，依赖 `ui`、`scene3d`），选项 `LNV_ENABLE_VIEWPORT3D`，默认开；没有 UI 或 Scene3D 时自动关。用到才链接：不登记这个控件的程序里没有它（`check_unused_parts` 守住）。
- 登记：`lnv_ui_register_widget_viewport3d(ui)`。和别的内建控件一样有固定编号 `LNV_WIDGET_VIEWPORT3D`，所以布局文件、`layoutc`、语言服务器直接认识它，不用 `widgets.json`。（原文说走动态登记、没有固定编号；那样每个用它的应用都要自己导出 `widgets.json`。）它不在 `lnv_ui_register_builtin_widgets` 里。

| 属性 | 类型 | 默认 | |
|---|---|---|---|
| `controller` | 枚举 `none`、`orbit`、`panZoom` | `orbit` | 谁动相机。`none`：应用自己（第一人称移动就这样写，用 `lnv_viewport3d_set_camera`） |
| `renderMode` | 枚举 `onDemand`、`continuous` | `onDemand` | `continuous`：看得见时每一帧都画，给随时间变化的自定义着色器用 |
| `msaaSamples` | 整数 0、1、2、4、8 | 4 | 机器做不到时取做得到的（见下）；0：按 `LnvR3dDesc` 的默认 |

背景用 `Control` 本来的 `background`：3D 画在透明的纹理上，下面就是控件自己的背景，纯色、渐变、图片、宽颜色、主题令牌、过渡、绑定都现成。没有写时透出后面的界面。默认可以拿焦点。读屏角色 `LNV_ROLE_GRAPH`，名字是 `accessibleName`；没有写 `accessibleDescription` 而控制器会动相机时，描述说“可以用方向键转动”。

**机器没有这一档采样数时**（2026-12-30）：先按 `LnvR3dCaps::max_msaa_samples` 夹住；显卡不一定每一档都有（lavapipe 只有 1 和 4），所以建纹理报 `LNV_ERR_UNSUPPORTED` 时退一步，先取更大的一档，没有再取更小的，最后是 1，照样画出来。这在 `lnv_r3d_end` 里做，自己用 `Render3D` 的程序也受益；每一档在每个设备上只记一条警告，写明用了哪一档，设备重建后重新试。视图实际用的档在它的状态里（`LnvViewport3DState_::msaa`），没有加公共函数。

### 5.2 公共 C API

```c
typedef struct LnvViewport3DOrbit {
    LnvVec3 target;          /* what the camera looks at and turns around */
    float   distance;        /* > 0 */
    float   yaw_rad;         /* 0: from +Z; to the right is positive */
    float   pitch_rad;       /* from above is positive; stays within 89 degrees */
    float   min_distance;    /* <= 0: a hundredth of the size of what was fitted */
    float   max_distance;    /* <= 0: a hundred times that */
} LnvViewport3DOrbit;

/* Between the scene and the end of the frame: draw meshes and particles that are not in the scene, add lights. Not a place to change
 * the UI, as in `draw`. */
typedef void (*LnvViewport3DRenderHook)(LnvR3dFrame *frame, void *user);

typedef struct LnvViewport3DConfig {
    uint32_t           size;           /* = sizeof(LnvViewport3DConfig) */
    LnvR3dEnv          env;            /* {0}: a neutral light from all sides */
    float              env_intensity;  /* <= 0 -> 1 */
    bool               draw_skybox;    /* the environment behind the scene, instead of the background of the widget */
    LnvR3dShadowConfig shadows;
    LnvR3dPostProcess  post;
} LnvViewport3DConfig;
LNV_INLINE LnvViewport3DConfig lnv_viewport3d_config_init(void);

/* The scene stays the application's; it may be destroyed at any time, before the node as well: the view is empty then.
 * `camera_or_zero`: a node of the scene with a camera, which the view looks through; `controller` does nothing then. */
LNV_API LnvResult lnv_viewport3d_bind(LnvUi *ui, LnvNode node, LnvScene3D *scene_or_null, LnvS3dNode camera_or_zero);
LNV_API LnvResult lnv_viewport3d_set_config(LnvUi *ui, LnvNode node, const LnvViewport3DConfig *config);
LNV_API LnvResult lnv_viewport3d_set_render_hook(LnvUi *ui, LnvNode node, LnvViewport3DRenderHook hook_or_null, void *user);
/* Only for what the scene does not know about: what a render hook draws, and textures whose pixels have been changed. */
LNV_API LnvResult lnv_viewport3d_invalidate(LnvUi *ui, LnvNode node);

LNV_API LnvResult lnv_viewport3d_set_orbit(LnvUi *ui, LnvNode node, const LnvViewport3DOrbit *orbit, bool animate);
LNV_API LnvResult lnv_viewport3d_get_orbit(const LnvUi *ui, LnvNode node, LnvViewport3DOrbit *out_orbit);
/* `aspect` 0: that of the view. `z_near` 0: a hundredth of the distance, and no end behind. */
LNV_API LnvResult lnv_viewport3d_set_camera(LnvUi *ui, LnvNode node, const LnvR3dCamera *camera);
LNV_API LnvResult lnv_viewport3d_get_camera(const LnvUi *ui, LnvNode node, LnvR3dCamera *out_camera);
LNV_API LnvResult lnv_viewport3d_fit_bounds(LnvUi *ui, LnvNode node, LnvR3dBounds world_bounds, bool animate);
```

`Scene3D` 加两个：

```c
/* Of all visible meshes, in the space of the scene. LNV_ERR_NOT_FOUND: there are none. */
LNV_API LnvResult lnv_s3d_bounds(LnvScene3D *scene, LnvR3dBounds *out_world_bounds);
/* Whether a clip on that clock is playing. */
LNV_API bool lnv_s3d_is_playing(const LnvScene3D *scene, LnvAnimClock clock);
```

最短的用法：登记，建节点，`lnv_viewport3d_bind(ui, view, scene, (LnvS3dNode){0})`。没有设过相机时，第一次画之前自动对准整个场景；场景那时还是空的，就等到里面有东西。

错误：不是 `Viewport3D` 的节点、不是有限数、场景和界面不在同一个 GPU 设备上，`LNV_ERR_INVALID_ARGUMENT`；节点或相机节点已经没有，`LNV_ERR_STALE_HANDLE`；在 `draw`、布局、读屏的回调里调用，`LNV_ERR_PRECONDITION`；别的线程，`LNV_ERR_WRONG_THREAD`。画 3D 时出错（内存、设备）记一条日志，留着上一张画面，不影响窗口的其余部分。

### 5.3 画界面之前的回调（所有控件都能用）

3D 要在 2D 的通道外面画。`LnvWidgetCallbacks` 末尾加一个可选的回调，用 `LNV_DESC_HAS` 判断有没有：

```c
typedef struct LnvWidgetPrepare {
    uint32_t      size;
    bool          in_view;       /* false: it has been out of view for a while, or the window is minimized. Let go of what can be made again */
    LnvGpuDevice *device;        /* that the UI is drawn with; with in_view an open frame */
    LnvRect       bounds;        /* as `draw` gets it, node-local DIP */
    float         content_scale; /* pixels per DIP */
} LnvWidgetPrepare;

void (*prepare)(const LnvWidgetSelf *self, const LnvWidgetPrepare *info);
```

1. `lnv_ui_draw`、`lnv_ui_draw_viewport` 一开始叫它，每个节点每次最多一次，只叫看得见的：排过版、可见、没有被父节点收起、和上级的裁剪框、窗口有交集。`MirrorView` 照着一个控件不算看得见它（5.10 第 13 条）。画布这时只是在记录，通道到 `lnv_render2d_end` 才打开，所以 `LnvApp`、自己写的循环、嵌入进别人程序的三种用法都不用改。
2. 它自己取命令缓冲、提交（`lnv_gpu_acquire_command_buffer`、`lnv_gpu_submit`）。提交的东西在画窗口的命令之前执行。不要在窗口的那个命令缓冲里也写同一张纹理：那个后执行，先记录。
3. 能做的事和 `draw` 一样：不能改界面；要下一帧就设定时器，或者 `lnv_node_invalidate_render`。
4. 离开视野两秒后叫一次 `in_view = false`，窗口最小化（`LnvApp`）时马上叫；这时可能没有打开的 GPU 帧，只能放掉东西。再看得见时又是 `in_view = true`。自己写循环的程序最小化时不会叫，内存留着。
5. 设备丢失以后，用 `lnv_gpu_device_generation` 和自己记的比，不同就重建。

没有这个回调的程序只多登记时的一次判断和 `lnv_ui_draw` 里的一次计数比较。

### 5.4 场景没变就不画

1. **视图自己知道**，应用不用叫 `invalidate`。场景被看着时，任何改变画面的调用都通知看它的视图：删、挪节点，父子关系，可见，网格、材质槽、骨骼、变形权重、灯、相机，动画步进动到的节点；`Render3D` 的 `lnv_r3d_mesh_update`、`lnv_r3d_material_update` 也算，删掉还在用的网格、材质、环境也算。值和原来一样的 `set_trs`、`set_visible`、`set_morph_weights` 不算。
2. 是通知，不是要别人来问的计数：窗口闲着时没有人来问，按钮的回调里挪了一个节点，要有人叫醒窗口。通知只在两次画之间的第一次有事可做，以后的只看一个标记，一万个节点的动画不会因此变慢。
3. 相机动了、大小变了、属性或配置变了、设备丢失、`renderMode` 是 `continuous`，也画。
4. 在 `LNV_ANIM_CLOCK_UI` 上播放的片段由视图带着走：看得见时每一帧 `lnv_s3d_update_clock(scene, LNV_ANIM_CLOCK_UI, 界面的时间)`，播完就停，不再要下一帧。两个视图看一个场景也只走一次，因为时间相同。应用因此不用写每帧的回调；用别的时钟的片段照旧由应用步进。应用自己叫 `lnv_s3d_update` 时不要再用界面时钟，否则走两遍。

### 5.5 离屏纹理

1. 格式 `RGBA8_UNORM`，编码 `LNV_GPU_ENCODING_FROM_FORMAT`（按 sRGB 写），预乘透明度，大小是控件的物理像素。画的时候和图片一样：宽颜色的窗口里由画布转换，不用两种纹理。色调映射以后在 0 到 1 之间；**HDR 的 3D 高光不做**，见 5.8。
2. 透明的地方要对：`Render3D` 的色调映射对颜色本身做，再乘透明度；泛光照到透明处时是加上去的光。背景不透明时和以前一位不差。
3. 圆角：控件有 `cornerRadius` 时画面跟着裁。
4. **大小在变**（拖分隔条、拖窗口边）：一百毫秒里最多重建一次。其余的帧用上一张，保持比例、按高度放大缩小、居中，两边不够的地方透出背景；相机的视角是竖直方向定的，所以这正是新画面中间的那一块，不会压扁。停下来以后补一张准的。
5. 看不见两秒后放掉（5.3 第 4 条），回来重建。`Render3D` 的中间纹理（HDR、多重采样、深度）比它大得多：现在按大小留最多三套，换着用不重建；视图放掉自己的纹理时，两秒没用过的也一起放。
   - **看得见但不动的也不占着**（2026-12-29，`review-05`）：视图十秒没有画过，就放掉它最后一次画用的那一套，和那一帧的级联阴影图；自己那张成品留着，界面照常画，不为此要帧（到点的是一次 `lnv_ui_update`，画面不重画）。再要画时重建。
   - 每一套记着最后一帧的编号，视图只放“自己画的是最后一帧”的那一套：同样大小的另一个视图后来画过，就轮到它的时候再放。从前走掉的视图会把别人还在用的也带走，下一帧重建，一起改了。
   - 代价：放掉以后再动的第一帧要重建这几张纹理。量过（2026-12-30，架构师和开发者各两遍；RTX 4070 Laptop，Release，2560×1440、4 倍采样，`B-R3D-MODEL` 的场景，每次静止到放掉为止再画一帧，取中位数）：

     | | 画着 | 静止 | 之后第一帧比平时多 |
     |---|---|---|---|
     | Direct3D 12 | 282.7 MB | 110.2 MB | 5.8–7.5 毫秒 |
     | Direct3D 11 | 260.9 MB | 260.9 MB，数字没有降 | 0.8 毫秒 |

     - Direct3D 12 的时间花在给两张多重采样的纹理建堆：颜色（118 MB）约 4 毫秒，深度（59 MB）约 2.2 毫秒，其余的都在 0.3 毫秒以下。堆带上 `D3D12_HEAP_FLAG_CREATE_NOT_ZEROED` 量不出差别，所以不是清零，没有留那个改动。压不到 4 毫秒以内，所以静止时间从两秒改成十秒：停下来看几秒再接着转，不会碰到这一帧；代价是这 172 MB 多占八秒。
     - Direct3D 11 上纹理是放掉了的，是驱动自己留着这些内存：`Flush` 再等三秒，数字不变；叫 `IDXGIDevice3::Trim` 才降下来（用一个只建、只放纹理的小程序确认的）。`Trim` 是给应用挂起时用的，会连别的缓存一起扔，这里不叫。所以在这个驱动上，静止时进程占的显存不会变少。
     - 别的显卡、Vulkan、Metal、GLES3 没有量。
6. 设备丢失时自己重建并重画；网格照 §6 第 3 条，要 `LNV_R3D_MESH_RETAIN_CPU_COPY` 或者应用重传。

### 5.6 用手转

| | `orbit` | `panZoom` |
|---|---|---|
| 左键拖、单指拖 | 绕着看的点转；拖过整个高度是 180° | 平移 |
| 右键拖、中键拖、Shift 加左键拖 | 平移，按下的那一点跟着指针 | 平移 |
| 滚轮、触摸板双指缩放、触屏双指张合 | 远近 | 以指针（两指中间）为中心缩放 |
| 触屏双指移动 | 平移 | 平移 |
| 方向键 | 转 10°；加 Shift 平移十分之一高 | 平移十分之一高 |
| `+`、`-` | 远近 1.25 倍 | 缩放 1.25 倍 |
| 双击、`Home` | 回到开始的样子 | 同左 |

- “开始的样子”是最近一次 `fit_bounds`、`set_orbit`、`set_camera` 或自动对准之后的相机。没有人动过相机时，视图大小变了会重新对准，整个模型一直看得见。
- 松手后按松手时的速度滑一小段（时间常数 0.15 秒），再按下就停；`animate` 的移动 0.25 秒。减少动画时两样都没有。
- 触屏上单指的拖动归视图（`touch_drag`），外面的滚动条区不动；`none` 时归外面。
- 右键没有拖动就松开：应用收到 `CLICK`，`LnvClickEventArgs.button` 是右键，在那里开菜单。按下的那一刻归视图，否则没法用右键平移。
- 相机节点（`bind` 的最后一个参数）不归控制器动。

### 5.7 生命周期

- 先销毁场景再销毁节点：场景通知看它的视图，视图变空，不留指针。在别的控件的 `draw`、在 `render_hook` 里销毁也行：这一帧正常收尾，下一帧是空的。
- 先销毁节点再销毁场景：视图不再看它。
- `LnvRender3D` 仍要比场景活得久（§6）。
- 几个视图看一个场景：网格、材质、环境共用，各有自己的纹理、相机、控制器。

### 5.8 以后（现在没有人要，或者没有量过）

- HDR 窗口里 3D 的高光：要 `RGBA16_FLOAT` 的纹理和不同的色调映射。
- 直接画进交换链（原来的 `direct`）、3D 太慢时隔帧画（原来的 `budgeted`）：离屏的一遍在 2560 × 1440 上值多少，先量（`B-R3D-*`）。
- 第一人称控制器：各游戏的移动规则不同，`none` 加 `set_camera` 十几行就能写。
- 相机改变时的事件、从屏幕上一点到场景的射线：有了 `get_camera` 应用能自己算；有人要时再加。

### 5.9 体积（Release，x64）

| 量什么 | 目标 | 实际（2026-12-29，MSVC） |
|---|---|---|
| 不用它的界面程序（`hello-ui`） | 1 KB 以内 | 1.0 KB |
| 登记自己的控件类的程序 | — | 再多 3.4 KB：5.3 的列表、可见性、两秒的规则，用到才链接 |
| 控件本身 | 12 KB 以内 | 14.9 KB；和它一起进来的还有场景的动画 6 KB、画布的 `draw_texture` 1.5 KB（已经用到的不再多） |
| 有 3D 场景、不用视图的程序 | 1 KB 以内 | 3.5 KB：通知 0.6，几种尺寸的纹理 1，透明背景的色调映射 2（着色器，三种格式各一份）。第一版是 10.7，着色器里同一段调色被展开了三次，改成循环 |

控件超出的部分是手势、按键、动画和相机换算，找不到单独一大块可以拿掉的；只有用它的程序才付。

### 5.10 做的时候和上面不同的地方，和补定下来的

1. `msaaSamples` 默认 4，不是 0。`LnvR3dDesc` 的默认是每像素一个样本，照它画出来边缘是锯齿；视图只在变了时画，多出来的代价小。
2. 双指要成对，`ui_touch.c` 从前只认应用自己的类和缩放区。登记类时多一个内部标记 `lnv_uireg_set_pinches_`，有它的内建控件也算；一根手指已经在转时放下第二根，就改成张合和平移。别的控件不变。
3. 开始的样子：透视镜头竖直 45°；`orbit`、`none` 从右 30°、上 20° 看，`panZoom` 从正面看。`set_orbit`、`fit_bounds` 保留镜头。
4. 滚轮一格 1.15 倍，和按键一样走 0.25 秒的动画，连着滚时从要去的地方接着算；触摸板和手指直接跟手。到了最近最远处，滚轮仍归视图，不让外面忽然滚起来。
5. Ctrl（Command）、Alt 加方向键不归视图。`=` 和 `+` 是一个键，不用按 Shift；数字键盘的也行。
6. `set_camera` 给的镜头有滚转时照画；用户一动手，滚转就没有了。双击和 `Home` 回来时连镜头和滚转一起回来。正交镜头的远近改的是宽度。
7. 相机节点被删了，视图用自己的相机接着画，不变空。
8. 有内边距和边框时画在它们里面，圆角跟着变小。
9. 没有子节点。要叠东西，和它一起放进 `Stack`。
10. 应用的类可以从它派生（`RFC-0043`）。
11. 多了两条内建的字：`LNV_UI_STR_VIEW_TURNS`、`LNV_UI_STR_VIEW_MOVES`，给读屏软件。
12. `prepare` 的实现（`ui_prepare.c`）和拖放一样挂在一张函数表上，由 `lnv_ui_register_widget` 和 `Viewport3D` 的登记函数装上。只用内建控件的程序里没有它；`check_unused_parts.py --functions=1` 看着，另有 `ext.viewport3d.unused`、`ext.viewport3d.unused_control` 看着 3D 和控件。
13. `MirrorView` 照的 `Viewport3D` 自己不在视野里时，镜子里是它最后一次的画面，两秒以后（或者从来没有看见过时）是空的：`prepare` 只叫看得见的节点。要一直照着，就让原来的那个留在视野里。

---

## 6. 线程模型、生命周期、设备丢失与错误码

1. **线程归属（`08-threading.md`）**：
   - `LnvRender3D`、`LnvScene3D`、`LnvExt::ModelImport`（含 GPU 纹理/网格上传）与 `LnvExt::Viewport3D` 均为**属主线程对象**（须与 `LnvGpuDevice` / `LnvUi` 同属一个线程）；跨线程误调返回 `LNV_ERR_WRONG_THREAD`；
   - 纯查询/数学函数（`lnv_r3d_caps`、`lnv_r3d_mat4_look_at`）标 `@thread any-thread`；
   - 后台线程可安全执行纯 CPU 解码/方块网格生成，生成后的原始字节/数组回传属主线程按每帧配额调 `lnv_r3d_mesh_update` 上传。
2. **稳态零堆分配**：
   - 交互稳定后（无新增网格/材质、无视口重建），`lnv_s3d_update` → `lnv_ui_draw`（里面 `lnv_r3d_begin`/`end`）全程 **0 次堆分配**（由 `LnvTrackingAllocator` 单元测试守卫）。
3. **设备丢失恢复（`07-memory-and-lifetime.md` §4，见 §8 OQ-4）**：
   - `LnvRender3D` 与 `LnvViewport3D` 记录上次 `lnv_gpu_device_generation(device)`；检测到代数递增时自动重建内部管线、默认贴图、BRDF LUT、阴影图、帧缓冲与离屏视口纹理；
   - 标记了 `LNV_R3D_MESH_RETAIN_CPU_COPY` 的网格自动重传；未标记的网格在重传前绘制返回 `LNV_ERR_DEVICE_LOST`，待调用方 `lnv_r3d_mesh_update` 后恢复。
4. **标准错误返回**：
   - `LNV_ERR_INVALID_ARGUMENT`（空指针、非法 `size`、越界参数、NaN 变换、节点成环、安全上限高于系统硬顶）；
   - `LNV_ERR_PRECONDITION`（未打开 GPU 帧、重复打开 `LnvR3dFrame`、在打开帧期间销毁 `Render3D`）；
   - `LNV_ERR_STALE_HANDLE`（已销毁句柄、材质引用已销毁的 `LnvGpuTexture`）；
   - `LNV_ERR_UNSUPPORTED`（设备无可用深度格式、glTF 未知 `extensionsRequired`、自定义着色器不含当前后端字节码）；
   - `LNV_ERR_LIMIT_EXCEEDED`（超出节点/深度/顶点/索引/文件/内存预算硬上限）；
   - `LNV_ERR_INVALID_DATA`（畸形 glTF/GLB/OBJ、非法 URI 协议或路径穿越）；
   - `LNV_ERR_OUT_OF_MEMORY` / `LNV_ERR_DEVICE_LOST` / `LNV_ERR_WRONG_THREAD`。

---

## 7. 验证、Golden 与性能基准计划

| 阶段任务 | 验证内容 |
|---|---|
| **`T6-R3D-01`** | `tests/render3d/` 单元测试（反向 Z 与标准 Z 切换、CSM 分级矩阵、256 关节 3×4 打包、视锥剔除、粘滞错误、设备丢失恢复、稳态零分配）；D3D11 / D3D12 / Vulkan / Metal 四后端离屏 Golden（无光照网格、PBR 金属度-粗糙度矩阵、多光源、CSM 阴影、透明排序、MSAA）；`LNV_ENABLE_RENDER3D=OFF` 零链接正反证 |
| **`T6-R3D-02`** | 骨骼蒙皮（含 256 关节与 GLES3 UBO 路径对照）、8 路变形目标、Bloom/ACES/AgX/Neutral/FXAA/SMAA 后处理、GPU/CPU 3D 粒子、自定义 3D 着色器（`render3d_custom.hlsli` + `test_shaderc.py`）单元与四后端 Golden；10 万帧零资源泄漏测试 |
| **`T6-S3D-01`** | `tests/scene3d/` 节点池/成环拒载/深度 128 上限/批量世界变换/骨架与 `CUBICSPLINE` 动画采样单测；`ModelImport`（glTF 2.0 + OBJ/MTL、原子失败回滚、可选无 `Image` 降级、路径穿越与 Windows 设备名拒载、德语 locale 浮点解析）单测；`fuzz_gltf` + `fuzz_obj` 接入 CI 60 s 冒烟与 `fuzz-extended.yml`；`LNV_ENABLE_SCENE3D=OFF` 与 `LNV_ENABLE_MODEL_IMPORT=OFF` 零链接正反证 |
| **`T6-VAL-01`** | `Viewport3D`（离屏合成、圆角/透明度裁剪、大小在变时不重建、场景没变不画、多视口共享、看不见时放掉、两种相机控制器、场景先销毁）单测与各后端 Golden；例子 `examples/model-viewer`（2026-12-29 修订：不做 `apps/model-viewer`）；新增 `B-R3D-MODEL` 与 `B-R3D-VOXEL` 基准并校准 `docs/performance/01-budget.md` §5；`LNV_ENABLE_VIEWPORT3D=OFF` 零链接正反证 |
| **`T7-GPU-01`** | 在 GLES 3.0 / 桌面 GL 3.3 后端上复跑 Render3D GLES3 子集 Golden（标准 Z、16 KiB UBO 蒙皮、2D 阴影图集回退、CPU 粒子回退），核实与四桌面后端视觉一致 |

---

## 8. 架构决策定案（已定案，Claude，2026-12-15，PR #265）

1. **OQ-1（已定案，Claude，2026-12-15：采用方案 A）**：
   - `LnvR3dToneMap` 提供 `NONE` / `NEUTRAL`（Khronos PBR Neutral）/ `ACES` / `AGX` 四种模式，**默认采用 `LNV_R3D_TONEMAP_NEUTRAL`**（与 Khronos glTF Sample Viewer 色彩一致、高饱和主色不偏色，直接服务 `apps/model-viewer` 视觉验收），游戏/风格化场景可按需选用 `ACES` 或 `AGX`。
   - *(已否决方案 B：默认 `ACES`。)*
2. **OQ-2（已定案，Claude，2026-12-15：采用方案 A）**：
   - `Viewport3D` 独立为可选 CMake 目标 **`Lunivect::Ext::Viewport3D`**（`modules.json` 键 `ext_viewport3d`，依赖 `ui` + `scene3d`，受 `LNV_ENABLE_VIEWPORT3D` 控制，头文件 `include/lunivect/ext/viewport3d.h`），与纯 2D 扩展库 `Lunivect::Ext`（`RFC-0023`）彻底解耦，避免 2D 工具应用链接 3D 栈。
   - *(已否决方案 B：并入 `Lunivect::Ext` 并条件依赖 `Scene3D`。)*
3. **OQ-3（已定案，Claude，2026-12-15：采用方案 A）**：
   - 保持已冻结的 `LnvAnimValue`（`animation.h`）布局不变；`Scene3D` 提供专用 `LnvS3dClip` 支持 `LnvQuat` Slerp、`CUBICSPLINE` Hermite 切线、8 路变形目标权重与大关键帧数，时钟、方向、填充模式和缓动复用 `Lunivect::Animation`。
   - *(已否决方案 B：扩张 `LnvAnimValue` 联合体。)*
4. **OQ-4（已定案，Claude，2026-12-15：采用方案 A）**：
   - 与 `07-memory-and-lifetime.md` §4 一致：内部管线/BRDF LUT/阴影图/离屏目标自动重建，大网格默认不在 CPU 留副本；需要自动重传的中小网格使用可选标志 `LNV_R3D_MESH_RETAIN_CPU_COPY`，未设标志的网格在 `generation` 变更后由调用方/导入器重传。
   - *(已否决方案 B：全部网格强制保留 CPU 镜像。)*
