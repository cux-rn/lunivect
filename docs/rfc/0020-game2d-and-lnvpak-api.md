# RFC-0020: Game2D 核心模块公共 API、Core `lnv_crc32c` 与 `.lnvpak` 资源包规范

- 状态：**Accepted（2026-12-10，Claude）**
- 作者：Neon
- 审查者：Claude
- 关联任务 / ADR / RFC：`T4-RFC-05`、`T4-G2D-01`、`T4-VAL-02`、`T4-BENCH-04`；前置规范 `docs/adr/0017-lsp-subtitles-pak-and-game2d-deps.md`（Accepted，PR #133）、`docs/rfc/0018-precise-input-timestamps.md`（Accepted，PR #134）、`specs/lnvpak-format.md`、`docs/multimedia/04-game2d-and-rhythm.md`、`docs/multimedia/01-time-and-clocks.md`、`docs/architecture/04-modules.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`

---

## 动机

`ADR-0017`（Accepted）与 `RFC-0018`（Accepted）已为 Phase 4 的 2D 游戏与高刷音游验证（`T4-G2D-01`、`T4-VAL-02` Lunivect Rhythm）定下四项基础约束：

1. **零新增第三方依赖（`ADR-0017` §4–§5）**：
   - `.lnvpak` v1 仅采用无压缩存储（预留 `compression` 枚举位）+ Castagnoli CRC32C 校验，不引入 LZ4/Zstd；
   - Phase 4 `Lunivect::Game2D` 内置纯 C17 确定性几何碰撞（AABB / 圆 / 凸多边形 SAT + 均匀网格），不入库 `Box2D v3`；
2. **CRC32C 迁入 Core（`ADR-0017` OQ-3）**：
   - 现有 `lnvl_crc32c` 仅在 Layout 内部（`src/layout/binary/lnvl_binary.h:28`），而 `Game2D` 不得依赖 `Layout`。由本 RFC 在 `Lunivect::Core` 新增公共函数 `lnv_crc32c` 与 `lnv_crc32c_update`，把实现迁入 `src/core/`，Layout 改为调用 `lnv_crc32c` 并保留 `.lnvlb` 测试向量作为回归；
3. **无独立 GPU 管线、严守零链接**：
   - `Lunivect::Game2D` 全部渲染经 `LnvCanvas`（`Render2D`）提交，不新建任何 GPU 管线或着色器；
   - 关闭 `LNV_ENABLE_GAME2D=OFF` 时零符号链接；
4. **音游时间解耦与失焦释放契约（`04-game2d-and-rhythm.md` §2、`RFC-0018` §3.3）**：
   - 输入边沿完整保留操作系统单调时间戳（兼容 `LnvEvent` 与 `RFC-0018` 独立 Raw Input 通道边沿），帧内多边沿不丢失；
   - 收到 `LNV_EVENT_WINDOW_FOCUS_LOST` 时自动释放全部活跃动作，防止切窗卡键。

本 RFC 同步配套独立二进制格式规范 [specs/lnvpak-format.md](../../specs/lnvpak-format.md)（v1.0 Normative），并定义 `include/lunivect/core/text.h` 的 CRC32C 增补、`include/lunivect/core/pak.h` 的通用 `.lnvpak` 资源包接口与 `include/lunivect/game2d.h` 的完整公共 C17/C++17 API（全部 `@stability experimental`）。

---

## 范围

| 子系统 | 本 RFC（Phase 4） | 延后 / 非目标 |
|---|---|---|
| Core CRC32C（`include/lunivect/core/text.h`） | `lnv_crc32c`、`lnv_crc32c_update`（Castagnoli `0x82F63B78`，零全局可变状态） | — |
| Core `.lnvpak` 资源包（`include/lunivect/core/pak.h`） | `LnvPak` 只读加载器 + `LnvFileSystem` 适配器（流式顺序 CRC 校验，不预读）+ `LnvPakBuilder` 写入器 | `.lnvpak` LZ4/Zstd 压缩（v2+ ADR） |
| 固定步长循环（`LnvG2dLoop`） | 固定步长模拟 + 插值因子 `alpha` + 死亡螺旋钳位，跨 60/144/240 Hz 确定性 | — |
| 输入状态与动作映射（`LnvG2dInput`） | 消费 `LnvEvent` 与高精度键盘边沿（零 Platform 依赖）；动作多绑定；帧内全部边沿与 OS 时间戳保留；失焦自动释放 | 手柄重映射 UI（留应用层） |
| Sprite / 图集 / 九宫格 / 帧动画 / 批处理 | `LnvG2dSprite`、`LnvG2dAtlas`、`LnvG2dFrameAnim`、`lnv_g2d_draw_sprites`（视锥剔除 + 稳定排序，稳态零分配） | 自定义 2D 灯光（Phase 6+） |
| Scene / 视差层 / `Camera2D` | `LnvG2dCamera2D`（世界↔屏幕互转、跟随、确定性创伤震动、画布矩阵压栈）；`LnvG2dScene`（最多 32 视差层） | — |
| TileMap（`LnvG2dTileMap`） | 多层网格（≤ 16 层、≤ 4,194,304 格）、脏重建缓存、O(1) 视锥格范围剔除 | Tiled `.tmj` 导入（工具/扩展，运行时无 JSON 解析器） |
| CPU 粒子发射器（`LnvG2dParticleEmitter`） | 预分配定容粒子池（≤ 65,536）、种子确定性 PRNG、稳态零分配 | GPU 粒子（Phase 6 评估） |
| 2D 碰撞与均匀网格（`LnvG2dShape` / `LnvG2dSpatialGrid`） | AABB / 圆 / 3–16 顶点凸多边形 SAT（含切触与退化保护）、点/射线/重叠查询、均匀网格宽相位 | 刚体物理求解器（`Box2D v3` 留作未来可选扩展，见 `ADR-0017` OQ-4） |
| 异步按场景资源管理（`LnvG2dAssets`） | 基于 `LnvJobExecutor` 与 `LnvFileSystem`（含 `.lnvpak`）异步加载、引用计数、按场景组卸载、分帧 GPU 上传 | — |
| 可选 2D 音效池（`LNV_HAS_AUDIO`） | `LnvG2dSfxPool`（基于 `LnvAudioOutput` 的复音一击音效 + 2D 声像） | — |

---

## 详细设计

### 一、Core 增补：Castagnoli CRC32C（`include/lunivect/core/text.h`）

按 `ADR-0017` OQ-3，将 Castagnoli CRC32C 置于 `include/lunivect/core/text.h`（紧邻既有 `lnv_hash_bytes`），实现位于 `src/core/`（只读常量查找表，零可变全局状态）：

```c
/**
 * Update a running Castagnoli CRC32C checksum (polynomial 0x82F63B78, reflected, iSCSI / RFC 3720)
 * with `len` bytes from `data`. Pass `crc = 0u` for the first chunk; the returned value is already
 * finalized so `lnv_crc32c_update(0u, data, len) == lnv_crc32c(data, len)` and multi-chunk streaming
 * equals one-shot computation bit-for-bit. Returns `crc` unchanged if `data == NULL` or `len == 0`.
 *
 * @thread any-thread (pure, stateless)
 * @ownership Borrows `data` for the call.
 * @return Updated CRC32C value.
 * @stability experimental
 */
LNV_API uint32_t lnv_crc32c_update(uint32_t crc, const void *data, size_t len);

/**
 * Compute Castagnoli CRC32C over `len` bytes (`lnv_crc32c("123456789", 9) == 0xE3069283u`).
 * Returns 0u when `data == NULL` or `len == 0`.
 *
 * @thread any-thread (pure, stateless)
 * @ownership Borrows `data` for the call.
 * @return CRC32C value.
 * @stability experimental
 */
LNV_API uint32_t lnv_crc32c(const void *data, size_t len);
```

- **Layout 迁移**：`src/layout/binary/lnvl_binary.c` 删除自建 `crc32c_step_`，`lnvl_crc32c` 直接转发至 `lnv_crc32c`，`crc32c_file_with_zeroed_slot_` 改为 3 次 `lnv_crc32c_update`；既有 `.lnvlb` 编码/解码回归测试与标准 `"123456789"` 向量（`0xE3069283u`）同时验证位级一致。

---

### 二、模块边界、句柄标签与线程归属

#### 2.1 模块依赖与零链接

- `Lunivect::Game2D` 强依赖 `Lunivect::Render2D`、`Lunivect::Animation`（传递依赖 `GPU`、`Core`），编译期可选依赖 `Lunivect::Audio`（`LNV_HAS_AUDIO`）与 `Lunivect::Image`（`LNV_HAS_IMAGE`，已在 `ADR-0017` §6 与 `tools/checks/modules.json` 登记）；
- **不依赖** `Platform`、`UI`、`Layout`、`Media`、`Text`；
- `LnvPak` 与 `LnvPakBuilder` 归属 **`Lunivect::Core`**（`include/lunivect/core/pak.h`，经 `core.h` 聚合），仅依赖 Core 自有的 `LnvFileSystem` 与 `lnv_crc32c`，纯 UI 应用（如 Opus / `player-demo`）无需链接 `Game2D` 即可挂载 `.lnvpak`；
- HUD / 菜单由应用层同时链接 `UI` 与 `Game2D`，共享同一 `LnvRender2D` 与 `LnvCanvas`（同一渲染通道顺序绘制游戏层再绘制 HUD 层）；
- 关闭 `LNV_ENABLE_GAME2D=OFF` 时不构建 `src/game2d/`，CI 链接检查验证零 `lnv_g2d_*` 符号。

#### 2.2 句柄标签分段（已登记至 `docs/architecture/07-memory-and-lifetime.md` §1）

为 `Game2D` 分配独占句柄标签段 **`0x80–0x8F`**（`LnvPak` / `LnvPakBuilder` 位于 Core 且为不透明指针，不占用句柄标签）：

```c
#define LNV_HANDLE_TAG_G2D_ATLAS   0x81u
#define LNV_HANDLE_TAG_G2D_ANIM    0x82u
#define LNV_HANDLE_TAG_G2D_TILEMAP 0x83u
#define LNV_HANDLE_TAG_G2D_EMITTER 0x84u
#define LNV_HANDLE_TAG_G2D_SCENE   0x85u
#define LNV_HANDLE_TAG_G2D_ASSET   0x86u
#define LNV_HANDLE_TAG_G2D_SFX     0x87u /* compiled only when LNV_HAS_AUDIO */
```

#### 2.3 系统对象、实体句柄与线程规则

```c
/* System objects (opaque pointers, owner-thread unless noted) */
typedef struct LnvG2dWorld   LnvG2dWorld;   /* owns entity pools (atlas/anim/tilemap/emitter/scene), scratch buffers */
typedef struct LnvG2dInput   LnvG2dInput;   /* timestamp-preserving input state & action map */
typedef struct LnvG2dAssets  LnvG2dAssets;  /* async scene-scoped asset loader & cache */
typedef struct LnvPak        LnvPak;        /* immutable opened .lnvpak archive (concurrent read-safe) */
typedef struct LnvPakBuilder LnvPakBuilder; /* mutable .lnvpak writer (single-threaded) */
typedef struct LnvG2dSpatialGrid LnvG2dSpatialGrid; /* uniform broad-phase collision grid */
#if defined(LNV_HAS_AUDIO)
typedef struct LnvG2dSfxPool LnvG2dSfxPool; /* 2D-panned polyphonic one-shot SFX pool */
#endif

/* Generational entity handles ({0} = null) */
typedef struct LnvG2dAtlas   { uint64_t id; } LnvG2dAtlas;
typedef struct LnvG2dAnim    { uint64_t id; } LnvG2dAnim;
typedef struct LnvG2dTileMap { uint64_t id; } LnvG2dTileMap;
typedef struct LnvG2dEmitter { uint64_t id; } LnvG2dEmitter;
typedef struct LnvG2dScene   { uint64_t id; } LnvG2dScene;
typedef struct LnvG2dAsset   { uint64_t id; } LnvG2dAsset;
#if defined(LNV_HAS_AUDIO)
typedef struct LnvG2dSfx     { uint64_t id; } LnvG2dSfx;
#endif
```

- **`[owner-thread]`**：`LnvG2dWorld`（与绑定的 `LnvRender2D` 同属主线程）、`LnvG2dInput`、`LnvG2dAssets`（控制/查询与 `poll` GPU 上传）、`LnvG2dSfxPool`；
- **`[any-thread]`（并发只读安全）**：已打开的 `LnvPak`（`find`、`entry_info`、`read_entry`、经 `lnv_pak_as_file_system` 的只读打开）；纯值数学函数（`LnvG2dLoop`、`LnvG2dCamera2D`、碰撞窄相位与射线）；
- **`[worker-thread]`**：`LnvG2dAssets` 后台在 `LnvJobExecutor` 仅做文件读取、`.lnvpak` CRC32C 校验与可选 PNG/JPEG CPU 解码，**绝不**接触 `LnvRender2D` / `LnvGpuDevice`；GPU 纹理创建只在属主线程 `lnv_g2d_assets_poll` 中执行。

---

### 三、固定步长模拟循环（`LnvG2dLoop`）

```c
typedef struct LnvG2dLoopDesc {
    uint32_t size;                /* = sizeof(LnvG2dLoopDesc) */
    int64_t  fixed_dt_ns;         /* simulation step duration (> 0; e.g. 8333333 for 120 Hz, 4166667 for 240 Hz) */
    int64_t  max_frame_dt_ns;     /* clamp huge frame deltas (spiral-of-death guard); 0 = 100 ms */
    uint32_t max_steps_per_frame; /* 0 = 8; clamped [1, 64] */
} LnvG2dLoopDesc;

typedef struct LnvG2dLoop {
    int64_t  fixed_dt_ns;
    int64_t  max_frame_dt_ns;
    uint32_t max_steps_per_frame;
    bool     initialized;
    int64_t  last_time_ns;
    int64_t  accumulator_ns;
    int64_t  sim_time_ns;         /* total simulated time = tick_index * fixed_dt_ns */
    uint64_t tick_index;
} LnvG2dLoop;

typedef struct LnvG2dLoopResult {
    uint32_t steps_executed;      /* 0..max_steps_per_frame */
    float    alpha;               /* interpolation factor in [0.0f, 1.0f) = accumulator / fixed_dt */
    int64_t  sim_time_ns;
    uint64_t tick_index;
    bool     clamped;             /* true if frame delta hit max_frame_dt_ns or max_steps_per_frame */
} LnvG2dLoopResult;

typedef void (*LnvG2dStepFn)(int64_t fixed_dt_ns, uint64_t tick_index, void *user);

LNV_API LnvResult lnv_g2d_loop_init(LnvG2dLoop *loop, const LnvG2dLoopDesc *desc);
LNV_API void      lnv_g2d_loop_reset(LnvG2dLoop *loop, int64_t start_time_ns);
LNV_API LnvResult lnv_g2d_loop_advance(LnvG2dLoop *loop, int64_t current_time_ns,
                                       LnvG2dStepFn step_fn, void *user,
                                       LnvG2dLoopResult *out_result);
```

- 严格值对象、零堆分配、不读系统时钟（调用方传入 `LnvAppFrame::present_time_ns` 或测试合成时钟）；首帧自动锚定 `last_time_ns = current_time_ns`（`steps = 0, alpha = 0`）；若单帧触发 `max_steps_per_frame` 截断，剩余累积量丢弃至 `< fixed_dt_ns` 避免后续帧持续落后。

---

### 四、保留 OS 时间戳的输入状态与动作映射（`LnvG2dInput`，对接 `RFC-0018`）

```c
#define LNV_G2D_MAX_ACTIONS            64u
#define LNV_G2D_MAX_BINDINGS_PER_ACTION 8u
#define LNV_G2D_MAX_EDGES_PER_FRAME    256u

typedef uint32_t LnvG2dAction; /* 0..LNV_G2D_MAX_ACTIONS-1 */

typedef uint32_t LnvG2dBindingKind;
#define LNV_G2D_BIND_NONE         0u
#define LNV_G2D_BIND_SCANCODE     1u /* USB HID scancode (LNV_SCANCODE_*), layout-independent */
#define LNV_G2D_BIND_MOUSE_BUTTON 2u /* LNV_MOUSE_BUTTON_* */

typedef struct LnvG2dBinding {
    LnvG2dBindingKind kind;
    uint32_t          code;
} LnvG2dBinding;

typedef struct LnvG2dInputEdge {
    int64_t  timestamp_ns; /* preserved OS monotonic timestamp (H-clock) */
    uint32_t scancode;     /* physical key/button code that triggered the edge */
    bool     pressed;      /* true = press edge, false = release edge */
    bool     is_repeat;    /* OS key auto-repeat (never treated as fresh press unless requested) */
    bool     synthetic;    /* true when generated on LNV_EVENT_WINDOW_FOCUS_LOST release */
} LnvG2dInputEdge;

LNV_API LnvResult lnv_g2d_input_create(LnvContext *ctx, LnvG2dInput **out_input);
LNV_API void      lnv_g2d_input_destroy(LnvG2dInput *input);

/* Action binding table (multi-binding per action; steady-state zero alloc) */
LNV_API LnvResult lnv_g2d_input_bind(LnvG2dInput *input, LnvG2dAction action, LnvG2dBinding binding);
LNV_API LnvResult lnv_g2d_input_unbind_all(LnvG2dInput *input, LnvG2dAction action);

/**
 * Enable or disable ignoring LNV_EVENT_KEY_DOWN/UP inside lnv_g2d_input_push_event.
 * Set `active = true` when feeding keyboard edges from RFC-0018's lnv_platform_raw_input_drain
 * via lnv_g2d_input_push_key_edge, preventing duplicate edges while still processing mouse/focus events.
 */
LNV_API void lnv_g2d_input_set_raw_keyboard_active(LnvG2dInput *input, bool active);

/* Frame lifecycle & event ingestion (zero heap allocation) */
LNV_API void lnv_g2d_input_begin_frame(LnvG2dInput *input); /* clears per-frame edge ring; keeps held state */
LNV_API void lnv_g2d_input_push_event(LnvG2dInput *input, const LnvEvent *ev);
LNV_API void lnv_g2d_input_push_key_edge(LnvG2dInput *input, uint32_t scancode,
                                         bool pressed, bool is_repeat, int64_t timestamp_ns);

/* Action & pointer queries (zero heap allocation) */
LNV_API bool     lnv_g2d_input_action_down(const LnvG2dInput *input, LnvG2dAction action);
LNV_API bool     lnv_g2d_input_action_pressed(const LnvG2dInput *input, LnvG2dAction action,
                                              int64_t *out_timestamp_ns); /* first non-repeat press this frame */
LNV_API bool     lnv_g2d_input_action_released(const LnvG2dInput *input, LnvG2dAction action,
                                               int64_t *out_timestamp_ns); /* first release this frame */
LNV_API uint32_t lnv_g2d_input_action_edges(const LnvG2dInput *input, LnvG2dAction action,
                                            LnvG2dInputEdge *out_edges, uint32_t max_edges);
LNV_API LnvVec2  lnv_g2d_input_pointer_pos(const LnvG2dInput *input);
```

- **失焦强制释放契约（引用 `RFC-0018` §3.3 第 3 条）**：`lnv_g2d_input_push_event` 收到 `LNV_EVENT_WINDOW_FOCUS_LOST` 时，立即清零所有物理键/鼠标按住位图，并为所有处于按下状态的动作追加一条 `pressed = false, synthetic = true, timestamp_ns = ev->timestamp_ns` 的释放边沿，彻底杜绝切窗卡键；
- **帧内多边沿全保留**：音游高密度连打在同一帧内可能出现多次按下/释放，`lnv_g2d_input_action_edges` 返回本帧该动作的**全部**边沿及各自原始 `timestamp_ns`（按时间序，上限 256 条/帧）。

---

### 五、Camera2D、Scene、Sprite、TileMap 与 CPU 粒子（全经 `Render2D` 提交）

#### 5.1 `LnvG2dCamera2D` 与视差 `LnvG2dScene`

```c
typedef struct LnvG2dCamera2D {
    LnvVec2 position;     /* world coordinates at viewport center */
    float   zoom;         /* > 0.0f; 1.0f = 1 world unit == 1 DIP */
    float   rotation_rad; /* clockwise radians (y-down, matching Render2D) */
    LnvRect viewport;     /* destination viewport in canvas DIP */
    /* Deterministic trauma shake state */
    float   trauma;       /* [0.0f, 1.0f] */
    float   shake_max_offset; /* DIP at trauma == 1 */
    float   shake_max_angle;  /* radians at trauma == 1 */
    float   shake_decay;      /* trauma units per second */
    uint64_t shake_seed;
    double  shake_time_s;
    LnvVec2 shake_offset_; /* computed by lnv_g2d_camera_step_shake */
    float   shake_angle_;
} LnvG2dCamera2D;

LNV_API LnvG2dCamera2D lnv_g2d_camera_default(LnvRect viewport);
LNV_API LnvMat3        lnv_g2d_camera_view_matrix(const LnvG2dCamera2D *cam, float parallax_x, float parallax_y);
LNV_API LnvVec2        lnv_g2d_camera_world_to_screen(const LnvG2dCamera2D *cam, LnvVec2 world_pt);
LNV_API LnvVec2        lnv_g2d_camera_screen_to_world(const LnvG2dCamera2D *cam, LnvVec2 screen_pt);
LNV_API LnvRect        lnv_g2d_camera_visible_bounds(const LnvG2dCamera2D *cam, float parallax_x, float parallax_y);
LNV_API void           lnv_g2d_camera_follow(LnvG2dCamera2D *cam, LnvVec2 target, float stiffness, float dt_s);
LNV_API void           lnv_g2d_camera_add_trauma(LnvG2dCamera2D *cam, float amount);
LNV_API void           lnv_g2d_camera_step_shake(LnvG2dCamera2D *cam, float dt_s);
LNV_API void           lnv_g2d_camera_push(LnvCanvas *canvas, const LnvG2dCamera2D *cam,
                                           float parallax_x, float parallax_y); /* clips to viewport + pushes view mat */
```

- `world_to_screen` 与 `screen_to_world` 构成精确数学互逆（含旋转、缩放、视口偏移与当前震动偏移），`visible_bounds` 返回包含旋转后视口四角的世界轴对齐包围盒用于视锥剔除。

#### 5.2 Sprite、图集、九宫格、帧动画与批处理

```c
#define LNV_G2D_SPRITE_FLIP_X     (1u << 0)
#define LNV_G2D_SPRITE_FLIP_Y     (1u << 1)
#define LNV_G2D_SPRITE_NINE_PATCH (1u << 2)

typedef struct LnvG2dSprite {
    LnvRender2DImage  image;        /* borrowed Render2D image handle */
    LnvRect           src_px;       /* source region in image pixels ({0,0,0,0} = whole image) */
    LnvVec2           position;     /* world position of pivot */
    LnvVec2           size;         /* world size (DIP at zoom=1) */
    LnvVec2           pivot;        /* normalized [0..1] (0.5, 0.5 = center) */
    float             rotation_rad; /* clockwise radians */
    LnvColor8         tint;         /* sRGB straight alpha (white = unchanged) */
    LnvCanvasSampling sampling;
    uint32_t          flags;        /* LNV_G2D_SPRITE_* */
    int32_t           layer;        /* primary sort key (ascending) */
    uint32_t          sort_key;     /* secondary sort key (ascending; ties preserve input order) */
    LnvInsets         nine_src_px;  /* used iff LNV_G2D_SPRITE_NINE_PATCH */
    LnvInsets         nine_dst;
} LnvG2dSprite;

typedef struct LnvG2dAtlasRegion {
    const char *name; /* optional, copied */
    LnvRect     rect_px;
} LnvG2dAtlasRegion;

typedef struct LnvG2dAnimFrame {
    LnvRect src_px;
    int64_t duration_ns; /* > 0 */
} LnvG2dAnimFrame;

typedef uint32_t LnvG2dAnimPlayMode;
#define LNV_G2D_ANIM_ONCE      0u
#define LNV_G2D_ANIM_LOOP      1u
#define LNV_G2D_ANIM_PING_PONG 2u

LNV_API LnvResult lnv_g2d_world_create(LnvContext *ctx, LnvRender2D *render2d, LnvG2dWorld **out_world);
LNV_API void      lnv_g2d_world_destroy(LnvG2dWorld *world);

LNV_API LnvResult lnv_g2d_atlas_create(LnvG2dWorld *world, LnvRender2DImage image,
                                       const LnvG2dAtlasRegion *regions, uint32_t region_count,
                                       LnvG2dAtlas *out_atlas);
LNV_API LnvResult lnv_g2d_atlas_create_grid(LnvG2dWorld *world, LnvRender2DImage image,
                                            uint32_t cell_w, uint32_t cell_h, uint32_t cols, uint32_t rows,
                                            LnvG2dAtlas *out_atlas);
LNV_API void      lnv_g2d_atlas_destroy(LnvG2dWorld *world, LnvG2dAtlas atlas);
LNV_API LnvResult lnv_g2d_atlas_region(const LnvG2dWorld *world, LnvG2dAtlas atlas,
                                       uint32_t index, LnvRect *out_rect_px);
LNV_API LnvResult lnv_g2d_atlas_find(const LnvG2dWorld *world, LnvG2dAtlas atlas,
                                     const char *name, LnvRect *out_rect_px);

LNV_API LnvResult lnv_g2d_anim_create(LnvG2dWorld *world, LnvRender2DImage image,
                                      const LnvG2dAnimFrame *frames, uint32_t frame_count,
                                      LnvG2dAnimPlayMode mode, LnvG2dAnim *out_anim);
LNV_API void      lnv_g2d_anim_destroy(LnvG2dWorld *world, LnvG2dAnim anim);
LNV_API LnvResult lnv_g2d_anim_sample(const LnvG2dWorld *world, LnvG2dAnim anim, int64_t elapsed_ns,
                                      LnvRender2DImage *out_image, LnvRect *out_src_px, bool *out_finished);

/**
 * Frustum-cull (when `cam != NULL`), stably sort by (layer, sort_key) using `world`'s reusable
 * scratch buffer (steady-state zero heap allocation), and submit to `canvas` via Render2D.
 */
LNV_API LnvResult lnv_g2d_draw_sprites(LnvG2dWorld *world, LnvCanvas *canvas,
                                       const LnvG2dCamera2D *cam,
                                       const LnvG2dSprite *sprites, uint32_t count);
```

#### 5.3 TileMap（`LnvG2dTileMap`）

```c
#define LNV_G2D_TILEMAP_MAX_LAYERS 16u
#define LNV_G2D_TILEMAP_MAX_CELLS  (4u * 1024u * 1024u) /* width * height <= 4,194,304 */
#define LNV_G2D_TILE_EMPTY         0u
#define LNV_G2D_TILE_FLIP_H        0x80000000u
#define LNV_G2D_TILE_FLIP_V        0x40000000u
#define LNV_G2D_TILE_ID_MASK       0x3FFFFFFFu /* 1-based tile index into tileset atlas (0 = empty) */

typedef struct LnvG2dTileMapDesc {
    uint32_t    size;
    LnvG2dAtlas tileset;
    uint32_t    width;        /* tiles */
    uint32_t    height;       /* tiles */
    uint32_t    layer_count;  /* 1..16 */
    float       tile_width;   /* world units (> 0) */
    float       tile_height;  /* world units (> 0) */
    LnvVec2     origin;       /* world origin of tile (0,0) top-left */
} LnvG2dTileMapDesc;

LNV_API LnvResult lnv_g2d_tilemap_create(LnvG2dWorld *world, const LnvG2dTileMapDesc *desc,
                                         LnvG2dTileMap *out_map);
LNV_API void      lnv_g2d_tilemap_destroy(LnvG2dWorld *world, LnvG2dTileMap map);
LNV_API LnvResult lnv_g2d_tilemap_set_tile(LnvG2dWorld *world, LnvG2dTileMap map,
                                           uint32_t layer, uint32_t x, uint32_t y, uint32_t tile);
LNV_API LnvResult lnv_g2d_tilemap_set_layer_data(LnvG2dWorld *world, LnvG2dTileMap map,
                                                 uint32_t layer, const uint32_t *tiles, uint32_t count);
LNV_API LnvResult lnv_g2d_tilemap_draw(LnvG2dWorld *world, LnvCanvas *canvas,
                                       const LnvG2dCamera2D *cam, LnvG2dTileMap map,
                                       uint32_t layer_mask); /* 0 = all layers */
```

- 每层维护仅在 `set_tile`/`set_layer_data` 标脏时重建的紧凑静态绘制表，绘制时根据 `lnv_g2d_camera_visible_bounds` 在 O(1) 内计算可见行列范围 `[col_min..col_max] × [row_min..row_max]`，稳态零堆分配。

#### 5.4 CPU 粒子发射器（`LnvG2dParticleEmitter`）与场景容器（`LnvG2dScene`）

```c
#define LNV_G2D_MAX_PARTICLES 65536u

typedef struct LnvG2dEmitterDesc {
    uint32_t         size;
    uint32_t         max_particles; /* 1..65536, pre-allocated once (zero alloc in step/draw) */
    uint64_t         seed;          /* deterministic PRNG seed (0 -> fixed default seed) */
    LnvRender2DImage image;         /* {0} = draw solid circle/rect via Render2D */
    LnvRect          src_px;
    LnvCanvasBlend   blend;         /* NORMAL or ADD */
    bool             world_space;
    float            rate_per_sec;  /* continuous emission rate */
    float            life_min_s, life_max_s;
    float            speed_min, speed_max;
    float            angle_rad, spread_rad;
    LnvVec2          gravity;
    float            drag;          /* [0..1] */
    float            size_start, size_end;
    float            spin_min_rad, spin_max_rad;
    LnvColor8        color_start, color_end;
} LnvG2dEmitterDesc;

LNV_API LnvResult lnv_g2d_emitter_create(LnvG2dWorld *world, const LnvG2dEmitterDesc *desc,
                                         LnvG2dEmitter *out_emitter);
LNV_API void      lnv_g2d_emitter_destroy(LnvG2dWorld *world, LnvG2dEmitter emitter);
LNV_API LnvResult lnv_g2d_emitter_set_position(LnvG2dWorld *world, LnvG2dEmitter emitter, LnvVec2 pos);
LNV_API LnvResult lnv_g2d_emitter_set_emitting(LnvG2dWorld *world, LnvG2dEmitter emitter, bool emitting);
LNV_API LnvResult lnv_g2d_emitter_burst(LnvG2dWorld *world, LnvG2dEmitter emitter, uint32_t count);
LNV_API LnvResult lnv_g2d_emitter_step(LnvG2dWorld *world, LnvG2dEmitter emitter, int64_t dt_ns);
LNV_API LnvResult lnv_g2d_emitter_draw(LnvG2dWorld *world, LnvCanvas *canvas,
                                       const LnvG2dCamera2D *cam, LnvG2dEmitter emitter);
LNV_API uint32_t  lnv_g2d_emitter_alive_count(const LnvG2dWorld *world, LnvG2dEmitter emitter);

/* Scene with up to 32 parallax layers */
#define LNV_G2D_MAX_SCENE_LAYERS 32u

typedef struct LnvG2dSceneLayerDesc {
    float parallax_x; /* 1.0 = world locked; 0.0 = screen locked */
    float parallax_y;
    float opacity;    /* [0..1], 0 treated as 1 only via helper */
    bool  visible;
} LnvG2dSceneLayerDesc;

LNV_API LnvResult lnv_g2d_scene_create(LnvG2dWorld *world, LnvG2dScene *out_scene);
LNV_API void      lnv_g2d_scene_destroy(LnvG2dWorld *world, LnvG2dScene scene);
LNV_API LnvResult lnv_g2d_scene_add_layer(LnvG2dWorld *world, LnvG2dScene scene,
                                          const LnvG2dSceneLayerDesc *desc, uint32_t *out_layer_index);
LNV_API LnvResult lnv_g2d_scene_layer_push(LnvG2dWorld *world, LnvG2dScene scene, uint32_t layer_index,
                                           LnvCanvas *canvas, const LnvG2dCamera2D *cam);
LNV_API void      lnv_g2d_scene_layer_pop(LnvCanvas *canvas);
```

---

### 六、2D 碰撞形状、SAT 与均匀网格查询（纯 C17 确定性几何）

```c
#define LNV_G2D_MAX_POLY_VERTS 16u

typedef uint32_t LnvG2dShapeKind;
#define LNV_G2D_SHAPE_AABB        1u
#define LNV_G2D_SHAPE_CIRCLE      2u
#define LNV_G2D_SHAPE_CONVEX_POLY 3u

typedef struct LnvG2dTransform2D {
    LnvVec2 position;
    float   rotation_rad; /* ignored for AABB (axis-aligned) */
} LnvG2dTransform2D;

typedef struct LnvG2dShape {
    LnvG2dShapeKind kind;
    union {
        struct { LnvVec2 half_extents; } aabb;                      /* > 0 */
        struct { float radius; } circle;                            /* > 0 */
        struct { LnvVec2 verts[LNV_G2D_MAX_POLY_VERTS]; uint32_t count; } poly; /* 3..16 strictly convex CCW */
    } u;
} LnvG2dShape;

typedef struct LnvG2dManifold {
    bool    hit;
    LnvVec2 normal;      /* unit vector pointing from A to B (MTV = -normal * depth separates A from B) */
    float   depth;       /* >= 0.0f; 0.0f on exact tangent touch (hit == true) */
    LnvVec2 contact;     /* representative contact point in world space */
} LnvG2dManifold;

typedef struct LnvG2dRayHit {
    bool    hit;
    float   t;           /* distance along normalized ray dir in [0, max_dist] */
    LnvVec2 point;
    LnvVec2 normal;
    uint64_t body_id;    /* populated by spatial grid raycast */
} LnvG2dRayHit;

/* Validates polygon convexity (strictly CCW, no collinear/self-intersecting/zero-area degeneracy) */
LNV_API LnvResult lnv_g2d_shape_convex_poly(const LnvVec2 *verts, uint32_t count, LnvG2dShape *out_shape);
LNV_API bool      lnv_g2d_collide(const LnvG2dShape *a, LnvG2dTransform2D ta,
                                  const LnvG2dShape *b, LnvG2dTransform2D tb,
                                  LnvG2dManifold *out_manifold);
LNV_API bool      lnv_g2d_point_in_shape(const LnvG2dShape *shape, LnvG2dTransform2D t, LnvVec2 pt);
LNV_API bool      lnv_g2d_raycast_shape(const LnvG2dShape *shape, LnvG2dTransform2D t,
                                        LnvVec2 origin, LnvVec2 dir, float max_dist, LnvG2dRayHit *out_hit);

/* Uniform spatial hash grid broad-phase (steady-state zero allocation after warm-up) */
typedef struct LnvG2dGridDesc {
    uint32_t size;
    float    cell_size;     /* > 0.0f */
    uint32_t initial_bodies;/* 0 = 256 */
    uint32_t bucket_count;  /* power of two; 0 = 1024 */
} LnvG2dGridDesc;

LNV_API LnvResult lnv_g2d_grid_create(LnvContext *ctx, const LnvG2dGridDesc *desc, LnvG2dSpatialGrid **out_grid);
LNV_API void      lnv_g2d_grid_destroy(LnvG2dSpatialGrid *grid);
LNV_API LnvResult lnv_g2d_grid_upsert(LnvG2dSpatialGrid *grid, uint64_t body_id, LnvRect world_aabb,
                                      uint32_t layer_mask);
LNV_API void      lnv_g2d_grid_remove(LnvG2dSpatialGrid *grid, uint64_t body_id);
LNV_API void      lnv_g2d_grid_clear(LnvG2dSpatialGrid *grid);
LNV_API uint32_t  lnv_g2d_grid_query_aabb(const LnvG2dSpatialGrid *grid, LnvRect aabb, uint32_t layer_mask,
                                          uint64_t *out_ids, uint32_t max_ids);
LNV_API uint32_t  lnv_g2d_grid_query_point(const LnvG2dSpatialGrid *grid, LnvVec2 pt, uint32_t layer_mask,
                                           uint64_t *out_ids, uint32_t max_ids);
LNV_API uint32_t  lnv_g2d_grid_query_ray(const LnvG2dSpatialGrid *grid, LnvVec2 origin, LnvVec2 dir,
                                         float max_dist, uint32_t layer_mask,
                                         uint64_t *out_ids, uint32_t max_ids); /* DDA grid traversal */
```

---

### 七、`.lnvpak` 读写器、异步按场景资源管理与可选 2D 音效池

#### 7.0 Core `LnvFileSystem` 追加可选 `seek` 回调（`include/lunivect/core/fs.h` 增补，1.0 前记录）

为支持大文件（背景视频、4 GiB `.lnvpak` 包及包内条目）通过统一的只读文件系统接口进行随机访问，在 `include/lunivect/core/fs.h` 的 `LnvFileSystem` 结构体末尾追加一个可选回调（不支持随机定位的前向流置为 `NULL`，与 `map` / `unmap` 保持一致）：

```c
typedef struct LnvFileSystem {
    LnvResult (*open_read)(void *user, const char *path, LnvFile **out_file);
    LnvResult (*read)(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read);
    LnvResult (*size)(void *user, LnvFile *file, uint64_t *out_size);
    void (*close)(void *user, LnvFile *file);
    void *user;
    LnvResult (*map)(void *user, LnvFile *file, const void **out_data, uint64_t *out_size);
    void (*unmap)(void *user, const void *data, uint64_t size);
    /* Optional, NULL when unsupported (forward-only stream). Seeks an open file handle to an
     * absolute byte offset in [0, file_size]. Returns LNV_ERR_INVALID_ARGUMENT if offset > size. */
    LnvResult (*seek)(void *user, LnvFile *file, uint64_t offset);
} LnvFileSystem;
```

- **内置实现**：`lnv_native_file_system()`、`LnvDirFileSystem` 与 `lnv_pak_as_file_system(pak)` **必须**实现 `seek`（`offset == size` 合法且后续 `read` 返回 0 字节；`offset > size` 返回 `LNV_ERR_INVALID_ARGUMENT` 且不改变当前位置）；
- **统一大包读取**：`lnv_pak_open_fs` 统一通过 `fs->seek` + `fs->read` 实现 4 GiB 资源包的 O(1) 头部/TOC 定位与按需条目读取，无需对原生文件系统做特殊分支；当外部传入无 `seek` 的自定义前向 `LnvFileSystem` 时，若支持 `map` 则走映射，否则按 `LNVPAK_MAX_MEMORY_BYTES` 上限读入内存。

#### 7.1 Core `.lnvpak` 读写器（`include/lunivect/core/pak.h`，严格实现 `specs/lnvpak-format.md`）

```c
#define LNV_PAK_SKIP_ENTRY_CRC (1u << 0) /* optional for trusted local packs; header & TOC CRC always verified */

typedef struct LnvPakOpenDesc {
    uint32_t size;
    uint32_t flags;       /* 0 = verify header + TOC at open, streaming CRC on sequential reads */
    bool     copy_memory; /* open_memory only: true = copy bytes */
} LnvPakOpenDesc;

typedef struct LnvPakEntryInfo {
    const char *path;          /* canonical UTF-8 (case-sensitive), valid until lnv_pak_destroy */
    uint32_t    path_len;
    uint64_t    unpacked_size;
    uint32_t    crc32c;
    uint8_t     compression;   /* 0 = NONE in v1 */
    uint8_t     asset_kind;
} LnvPakEntryInfo;

LNV_API LnvResult            lnv_pak_open_fs(LnvContext *ctx, const LnvFileSystem *fs, const char *path,
                                             const LnvPakOpenDesc *desc, LnvPak **out_pak); /* fs == NULL -> native */
LNV_API LnvResult            lnv_pak_open_memory(LnvContext *ctx, const void *data, size_t size,
                                                 const LnvPakOpenDesc *desc, LnvPak **out_pak);
LNV_API void                 lnv_pak_destroy(LnvPak *pak);
LNV_API uint32_t             lnv_pak_entry_count(const LnvPak *pak);
LNV_API LnvResult            lnv_pak_entry_info(const LnvPak *pak, uint32_t index, LnvPakEntryInfo *out_info);
LNV_API LnvResult            lnv_pak_find(const LnvPak *pak, const char *canonical_path, uint32_t *out_index);
LNV_API LnvResult            lnv_pak_read_entry(const LnvPak *pak, uint32_t index, void *out_buf, size_t buf_size,
                                                size_t *out_bytes_read);
LNV_API const LnvFileSystem *lnv_pak_as_file_system(const LnvPak *pak); /* borrowed read-only view; implements seek & map */

/**
 * Query whether a file handle opened from `lnv_pak_as_file_system(pak)` has completed a full
 * sequential CRC32C check (`true` only after reaching EOF sequentially without seeking and matching
 * `data_crc32c`; `false` while mid-stream, after any seek, or with SKIP_ENTRY_CRC).
 */
LNV_API bool                 lnv_pak_file_crc_verified(const LnvFile *file);

/* Builder for tests, apps/rhythm, and asset packing tools (rejects ASCII case collisions with INVALID_ARGUMENT).
 * Never writes through LnvFileSystem (which is read-only). */
LNV_API LnvResult lnv_pak_builder_create(LnvContext *ctx, LnvPakBuilder **out_builder);
LNV_API void      lnv_pak_builder_destroy(LnvPakBuilder *builder);
LNV_API LnvResult lnv_pak_builder_add_bytes(LnvPakBuilder *builder, const char *canonical_path,
                                            uint8_t asset_kind, const void *data, size_t size);
/* Writes to a native UTF-8 OS path directly (not via LnvFileSystem). */
LNV_API LnvResult lnv_pak_builder_write_file(LnvPakBuilder *builder, const char *native_path);
/* Allocates output buffer from `allocator` (NULL = lnv_default_allocator()); caller frees with
 * lnv_free(allocator, data, size, 1u). */
LNV_API LnvResult lnv_pak_builder_write_memory(LnvPakBuilder *builder, const LnvAllocator *allocator,
                                               uint8_t **out_data, size_t *out_size);
```

- **条目读取、`seek`、`map` 与 CRC 校验语义（`specs/lnvpak-format.md` §6）**：
  - `lnv_pak_as_file_system` 的 `open_read` **绝不预读整个条目**（避免百 MB 背景视频打开卡顿）；顺序读取期间逐块累加 `lnv_crc32c_update`，到达条目末尾时校验并在不匹配时于最后一次 `read` 返回 `LNV_ERR_INVALID_DATA`；
  - **随机访问（`seek`）**：`lnv_pak_as_file_system(pak)` 实现 `LnvFileSystem::seek`。句柄一旦调用 `seek`，立即停止增量 CRC 校验并标记 `crc_verified = false`（经 `lnv_pak_file_crc_verified` 查询）；大视频等流式消费者走 `seek` + `read`；
  - **零拷贝映射（`map` / `unmap`）**：当底层 `LnvPak` 已内存映射（`open_fs` 且底层支持并映射）或位于内存中（`open_memory`）时，`map` 直接返回条目数据区间的只读指针（零拷贝，`unmap` 为空操作，调用方须保证映射视图在 `lnv_pak_destroy(pak)` 之前释放），并在返回前校验整个条目的 `data_crc32c`（不匹配返回 `LNV_ERR_INVALID_DATA`，除非打开时设置了 `LNV_PAK_SKIP_ENTRY_CRC`）；若底层包未映射（仅按需 `seek` + `read`），`map` 返回 `LNV_ERR_UNSUPPORTED`（`lnv_fs_view_open` 自动回退拷贝）；小资源走 `map`；
  - `lnv_pak_read_entry` 整块读入内存并立即校验；条目 CRC 仅用于**损坏检测**，不构成安全边界，所有下游解析器（图片/音频/视频/布局）必须独立抵御恶意输入。

#### 7.2 异步按场景资源管理器（`LnvG2dAssets`）

```c
typedef uint32_t LnvG2dAssetKind;
#define LNV_G2D_ASSET_RAW_BYTES 1u /* arbitrary byte blob */
#define LNV_G2D_ASSET_IMAGE     2u /* decoded RGBA8 -> LnvRender2DImage (requires LNV_HAS_IMAGE, see OQ-1) */

typedef uint32_t LnvG2dAssetState;
#define LNV_G2D_ASSET_LOADING 0u
#define LNV_G2D_ASSET_READY   1u
#define LNV_G2D_ASSET_FAILED  2u

LNV_API LnvResult lnv_g2d_assets_create(LnvContext *ctx, LnvRender2D *render2d, const LnvFileSystem *fs,
                                        LnvG2dAssets **out_assets); /* fs == NULL -> native; may be lnv_pak_as_file_system(pak) */
LNV_API void      lnv_g2d_assets_destroy(LnvG2dAssets *assets);

/* Async load deduplicated by path; refcount incremented and tagged with `scene_group` (0 = global) */
LNV_API LnvResult lnv_g2d_assets_load_async(LnvG2dAssets *assets, const char *path,
                                            LnvG2dAssetKind kind, uint32_t scene_group,
                                            LnvG2dAsset *out_asset);
LNV_API LnvResult lnv_g2d_assets_retain(LnvG2dAssets *assets, LnvG2dAsset asset);
LNV_API void      lnv_g2d_assets_release(LnvG2dAssets *assets, LnvG2dAsset asset);
LNV_API void      lnv_g2d_assets_unload_group(LnvG2dAssets *assets, uint32_t scene_group);

/* Owner-thread poll: completes up to `max_uploads` ready CPU-decoded assets into Render2D images (0 = all) */
LNV_API LnvResult lnv_g2d_assets_poll(LnvG2dAssets *assets, uint32_t max_uploads, uint32_t *out_completed);
LNV_API LnvG2dAssetState lnv_g2d_assets_state(const LnvG2dAssets *assets, LnvG2dAsset asset, LnvResult *out_error);
LNV_API LnvResult lnv_g2d_assets_get_image(const LnvG2dAssets *assets, LnvG2dAsset asset,
                                           LnvRender2DImage *out_image);
LNV_API LnvResult lnv_g2d_assets_get_bytes(const LnvG2dAssets *assets, LnvG2dAsset asset,
                                           const void **out_data, size_t *out_size);
```

#### 7.3 可选 2D 音效池（`#if defined(LNV_HAS_AUDIO)`，见 OQ-4）

```c
#if defined(LNV_HAS_AUDIO)
LNV_API LnvResult lnv_g2d_sfx_pool_create(LnvContext *ctx, LnvAudioOutput *output, uint32_t max_voices,
                                          LnvG2dSfxPool **out_pool); /* max_voices 0 = 16, clamped [1, 64] */
LNV_API void      lnv_g2d_sfx_pool_destroy(LnvG2dSfxPool *pool);
LNV_API LnvResult lnv_g2d_sfx_load_pcm(LnvG2dSfxPool *pool, const LnvAudioSpec *spec,
                                       const void *pcm, uint64_t frames, LnvG2dSfx *out_sfx);
LNV_API void      lnv_g2d_sfx_destroy(LnvG2dSfxPool *pool, LnvG2dSfx sfx);
/* Zero heap allocation during playback; pan in [-1, +1] (helper computes pan from world_x vs camera) */
LNV_API LnvResult lnv_g2d_sfx_play(LnvG2dSfxPool *pool, LnvG2dSfx sfx, float gain, float pan);
#endif
```

---

### 八、测试、Golden 与 Fuzz 计划（对应 `T4-G2D-01`）

1. **Core CRC32C**：标准向量（空串、`123456789` → `0xE3069283u`）、分块流式 `lnv_crc32c_update` 与一次性 `lnv_crc32c` 位级等价、既有 `.lnvlb` 编码/解码回归；
2. **固定步长与输入**：60 / 144 / 240 Hz 同一总时长步进确定性一致；死亡螺旋钳位测试；`LnvG2dInput` 帧内多边沿 OS 时间戳全保留、Raw Input 去重开关、`LNV_EVENT_WINDOW_FOCUS_LOST` 合成释放防卡键；
3. **Camera2D / 碰撞**：`world_to_screen` ↔ `screen_to_world` 旋转/缩放/震动往返误差 `< 1e-4`；AABB/圆/凸多边形 SAT（含边界切触、深度 0、凹/退化多边形拒绝）、射线检测、均匀网格与暴力比对 100% 一致；
4. **渲染与稳态零分配**：Sprite/九宫格/TileMap/粒子三后端离屏 Golden（D3D11/Vulkan/Metal）；1,000 精灵 + TileMap + 2,000 粒子稳态帧计数分配器断言 0 堆分配；
5. **`.lnvpak`、`LnvFileSystem::seek` 与异步资源**：原生 / `LnvDirFileSystem` / `LnvPak` 的 `seek`（含越界拒绝与 EOF 边界）；pak 句柄 `seek` 后停检并置 `crc_verified = false`；pak `map` 零拷贝指针与全条目 CRC 校验（含 `SKIP_ENTRY_CRC` 与未映射包回退 `UNSUPPORTED`）；`write_file` / `write_memory` 往返打包/读取/CRC 损坏检测/路径穿越拒绝/重复键与 ASCII 大小写冲突拒绝/重叠区间拒绝/非 0 压缩返回 `UNSUPPORTED`/按场景组卸载零泄漏、`fuzz_lnvpak` 60 s 冒烟；
6. **零链接守卫**：`LNV_ENABLE_GAME2D=OFF` 验证零 `Game2D` 符号链接。

---

## 审定决议（2026-12-10，Claude）

1. **OQ-1（`Game2D → Image` 可选依赖边）**：采纳 **方案 A**。`tools/checks/modules.json` 为 `game2d` 新增可选边 `"image"`（`"optional": ["audio", "image"]`，与 `text` 的 `"optional": ["image"]` 对称），已同步补记入 `ADR-0017` §6 与 `DECISIONS.md`。
2. **OQ-2（`LnvPak` 归属模块）**：采纳 **方案 B**。`LnvPak`（读取器 + `lnv_pak_as_file_system`）与 `LnvPakBuilder` 均放入 **`Lunivect::Core`**（`include/lunivect/core/pak.h`，由 `core.h` 聚合），使纯 UI 应用（如 Opus / `player-demo`）无需链接 `Game2D` 即可挂载 `.lnvpak`；`LnvG2dAssets` 保留在 `Game2D` 并经 `LnvFileSystem` 读取。
3. **OQ-3（句柄标签段）**：确认 `Game2D` 独占句柄标签段 `0x80–0x8F`（`0x81–0x87`），已登记至 `docs/architecture/07-memory-and-lifetime.md` §1；`LnvPak` 为 Core 不透明指针，不占标签。
4. **OQ-4（可选 2D 音效池）**：采纳 **方案 A**。在 `#if defined(LNV_HAS_AUDIO)` 下提供 `LnvG2dSfxPool` 供 Rhythm 等零分配复用。
5. **`.lnvpak` 规范定稿（`specs/lnvpak-format.md` 转 `Normative`）**：
   - `lnv_pak_as_file_system` 打开条目不预读，顺序读取边读边累加 CRC 并在 EOF 校验（不匹配则末次 `read` 返回 `LNV_ERR_INVALID_DATA`），发生 `seek` 后停止校验并标记 `crc_verified = false`（`lnv_pak_file_crc_verified`）；条目 CRC 仅用于损坏检测而非安全边界，头与 TOC CRC 打开时强制校验；
   - 路径按原始 UTF-8 字节区分大小写、不做 Unicode 规范化，打包器对仅 ASCII 大小写不同的路径返回 `LNV_ERR_INVALID_ARGUMENT`；
   - `path_pool_offset` 必须严格等于 `toc_offset + entry_count * 48`。
6. **§7.0 / §7.1 修订（2026-12-10，Claude；实现前对照 `core/fs.h` 发现的三处接口冲突定案）**：
   - **打包器写文件**：取消通过只读 `LnvFileSystem` 写入的 `write_fs`，改为 `lnv_pak_builder_write_file(builder, native_path)` 与 `lnv_pak_builder_write_memory(builder, allocator, &out_data, &out_size)`；
   - **通用随机访问（方案 B）**：在 `include/lunivect/core/fs.h` 的 `LnvFileSystem` 末尾追加可选回调 `LnvResult (*seek)(void *user, LnvFile *file, uint64_t offset)`（不支持时为 `NULL`，1.0 前 Core 公共结构追加改动并记入 `DECISIONS.md`）；原生文件系统、`LnvDirFileSystem` 与 `lnv_pak_as_file_system(pak)` 均实现 `seek`；pak 句柄一旦 `seek` 立即停止 CRC 校验并标记 `crc_verified = false`；pak 文件系统同时实现 `map`（底层已映射或在内存时零拷贝返回条目指针并校验全条目 CRC，除非设置 `SKIP_ENTRY_CRC`；小资源走 `map`，大视频走 `seek` + `read`）；
   - **常量性**：`lnv_pak_open_fs`、`lnv_pak_as_file_system`、`lnv_g2d_assets_create` 统一使用 `const LnvFileSystem *`（`fs == NULL` 表示原生文件系统）；4 GiB 资源包统一走 `fs->seek`，无需对原生文件系统特殊处理。
