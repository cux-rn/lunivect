# RFC-0005: GPU Phase 2 增补：2D 纹理数组与 GPU 计时

- 状态：Accepted（2026-12-04）
- 作者：Claude
- 审查者：负责人授权 Claude 决定技术方向（DECISIONS.md 2026-12-04）；非作者技术复核由实现者（Neon）在 T2-GPU-01 第二步中完成，发现问题走修订
- 关联任务 / ADR：T2-RFC-01 的 GPU 部分（Render2D 部分另写 RFC）；T2-GPU-01 第二步；RHI §10（Phase 2：纹理数组、时间戳查询）；Render2D §5、§7；09-frame-scheduling §10；ADR-0003

## 动机

- **纹理数组**：Render2D 的图集（Render2D §5）把字形与小图片放在纹理数组的层里，一个批次最多绑定 4 个纹理数组加 1 个普通纹理（§7 第 2 条）。这样大多数图元共用一次绑定，批次数才能压下来。RHI 现在只有单层 2D 纹理。
- **GPU 计时**：
  - 09 §10 的帧统计要记录 `gpu_time_ns`；
  - 性能预算 B-R2D-UI 要 GPU 时间（T2-BENCH-02）；
  - Render2D 的性能工作需要按阶段看 GPU 耗时。

  现在只有 `LnvGpuCaps::timestamp_queries` 这个能力位，没有 API。

## 详细设计

### 一、2D 纹理数组

#### 新增与修改的声明（`lunivect/gpu.h`）

```c
typedef uint32_t LnvGpuTextureDimension;
#define LNV_GPU_TEXTURE_DIMENSION_2D 0u
#define LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY 1u

typedef struct LnvGpuTextureDesc {
    uint32_t size;                /* = sizeof(LnvGpuTextureDesc) */
    LnvGpuFormat format;
    uint32_t width;
    uint32_t height;
    uint32_t mip_levels;          /* 0 = 1 */
    uint32_t sample_count;        /* 0 = 1 */
    LnvGpuTextureUsage usage;
    const char *debug_name;       /* optional, copied */
    /* RFC-0005 (read only when `size` covers them) */
    LnvGpuTextureDimension dimension;   /* 0 = 2D */
    uint32_t array_layers;        /* 2D_ARRAY: 1..LnvGpuCaps::max_texture_array_layers (0 = 1); 2D: 0 or 1 */
} LnvGpuTextureDesc;

typedef struct LnvGpuTextureRegion {
    uint32_t mip;
    uint32_t x, y;
    uint32_t width, height;       /* 0, 0 = the whole mip level */
    uint32_t layer;               /* RFC-0005: array layer; 0 for 2D textures */
} LnvGpuTextureRegion;

#define LNV_GPU_BINDING_TEXTURE_ARRAY 4u   /* new LnvGpuBindingKind: HLSL Texture2DArray */
```

#### 语义

- **维度决定视图类型**：`2D_ARRAY` 纹理即使只有 1 层也是数组，着色器里是 `Texture2DArray`。`2D` 纹理对应 `Texture2D`。
  - Vulkan：视图类型分别是 `VK_IMAGE_VIEW_TYPE_2D_ARRAY` 与 `_2D`；
  - D3D11：SRV 维度分别是 `TEXTURE2DARRAY` 与 `TEXTURE2D`；
  - Metal：分别是 `MTLTextureType2DArray` 与 `2D`。
- **初始数据**：`lnv_gpu_texture_create` 的 `initial` 非 NULL 时，指向 `array_layers` 个 `LnvGpuTextureData`，依次是第 0、1、… 层的 mip 0。2D 纹理不变，仍是 1 个。
- **按层上传与回读**：`lnv_gpu_texture_update` 与 `lnv_gpu_cmd_copy_texture_to_buffer` 用 `region.layer` 选层，越界返回 `LNV_ERR_INVALID_ARGUMENT`。一次只处理一层。
- **绑定检查**：`LNV_GPU_BINDING_TEXTURE` 的绑定只接受 2D 纹理，`LNV_GPU_BINDING_TEXTURE_ARRAY` 的绑定只接受 2D_ARRAY 纹理。不匹配时是录制错误 `LNV_ERR_INVALID_ARGUMENT`，由 `lnv_gpu_cmd_error` 与 submit 报告。两种绑定共用纹理槽位（`LNV_GPU_MAX_TEXTURE_SLOTS`，D3D11 的 t#）。
- **着色器反射**：`tools/shaderc` 从 DXBC 反射（RDEF 的 `D3D_SRV_DIMENSION_TEXTURE2DARRAY`）生成 `LNV_GPU_BINDING_TEXTURE_ARRAY`。SPIR-V 与 MSL 由同一份 HLSL 生成，绑定声明共用。
- **不在本 RFC 范围内**：
  - 2D_ARRAY 纹理作为渲染目标：带 `RENDER_TARGET` 用途创建时返回 `LNV_ERR_NOT_IMPLEMENTED`，并登记在 feature-matrix。以后给颜色附件加 `layer` 时再支持。
  - 纹理之间的复制、立方体纹理、3D 纹理。
  - 导入宿主的数组纹理：`lnv_gpu_texture_import_*` 只接受 2D。
- **尺寸检查**：总字节数用溢出检查的辅助函数计算（宽 × 高 × 每像素字节 × 层数，再加 mip 链）。宽、高仍受 `LNV_GPU_TEXTURE_SIZE_LIMIT` 限制，层数受 `max_texture_array_layers` 限制。
- **设备丢失**：恢复时和其他纹理一样按描述重建，内容未定义（RFC-0001）。

### 二、GPU 计时

#### 新增声明（`lunivect/gpu.h`）

```c
#define LNV_GPU_MAX_TIMING_SCOPES 32u     /* per frame; more are dropped and counted */
#define LNV_GPU_TIMING_HISTORY 8u         /* completed frames whose results are kept */

/**
 * Turn GPU timing on or off. Takes effect at the next lnv_gpu_begin_frame; off by default.
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (without LNV_GPU_FEAT_FRAME_TIMING), LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_set_timing(LnvGpuDevice *device, bool enabled);

/**
 * Time the commands recorded between begin and end. Outside a render pass (portable to Metal,
 * which samples counters at encoder boundaries). Scopes nest; begin and end must be in the same
 * command buffer. `label` is not copied: it must stay valid until the frame's results have been
 * read or have left the history (string literals). No-ops while timing is off.
 * Recording errors (lnv_gpu_cmd_error): end without begin, a scope still open at submit, either call
 * inside a render pass -> LNV_ERR_PRECONDITION.
 * @thread owner thread
 */
LNV_API void lnv_gpu_cmd_begin_timing(LnvGpuCommandBuffer *cmd, const char *label);
LNV_API void lnv_gpu_cmd_end_timing(LnvGpuCommandBuffer *cmd);

typedef struct LnvGpuTimingScope {
    const char *label;
    uint32_t depth;               /* 0 = outermost */
    uint64_t begin_ns;            /* from the frame's first GPU timestamp */
    uint64_t end_ns;
} LnvGpuTimingScope;

typedef struct LnvGpuFrameTiming {
    uint64_t frame;
    uint64_t gpu_ns;              /* start of the frame's first command buffer to the end of its last */
    uint32_t scope_count;         /* scopes measured; may exceed the capacity passed in */
    uint32_t dropped_scopes;      /* beyond LNV_GPU_MAX_TIMING_SCOPES */
} LnvGpuFrameTiming;

/**
 * Results of a completed frame. Copies up to `scope_capacity` scopes (in begin order) to `scopes`
 * (may be NULL when the capacity is 0).
 * @return LNV_OK;
 *         LNV_ERR_BUSY (the frame has not completed yet);
 *         LNV_ERR_NOT_FOUND (timing was off for that frame, it is older than LNV_GPU_TIMING_HISTORY
 *         completed frames, or the measurement is unusable: D3D11 reported a disjoint interval, or the
 *         device was lost before the results were read);
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_frame_timing(LnvGpuDevice *device, uint64_t frame, LnvGpuFrameTiming *out,
                                       LnvGpuTimingScope *scopes, uint32_t scope_capacity);
```

#### 语义

- **时间单位**：纳秒。只给出时长和相对帧起点的偏移，不换算成 CPU 时钟。与 `lnv_time_now_ns` 对齐需要校准时间戳（Vulkan 的 `VK_EXT_calibrated_timestamps` 等），留给以后的 RFC。
- **`gpu_ns` 的含义**：从帧内第一个命令缓冲开始执行到最后一个结束。如果 CPU 在两次提交之间停顿，GPU 的空闲时间也会算在里面。需要纯执行时间时，用作用域测量。
- **稳态零分配**：
  - 每个帧槽在 `lnv_gpu_set_timing` 打开时一次性分配好查询资源：每帧 2 个帧时间戳，加上作用域用的 2 × `LNV_GPU_MAX_TIMING_SCOPES` 个；
  - 结果历史是固定大小的环形缓冲；
  - 超出上限的作用域不报错，只计入 `dropped_scopes`。
- **嵌入模式**：
  - 宿主报告完成的设备（`lnv_gpu_frame_completed`）也支持计时：结果在宿主报告该帧完成后可读。
  - Vulkan 嵌入时，时间戳写进宿主的命令缓冲；查询池归 Lunivect。
- **设备丢失**：未读的结果丢弃（`LNV_ERR_NOT_FOUND`）。恢复后如果计时仍是打开的，会在新设备上重新分配查询资源。
- **空帧**（2026-12-04 修订，回答 Neon 的问题）：计时打开、但在 `begin_frame` 与 `end_frame` 之间一次也没有提交的帧，帧完成后 `lnv_gpu_frame_timing` 返回 `LNV_OK`，`gpu_ns = 0`、`scope_count = 0`。帧完成之前仍返回 `LNV_ERR_BUSY`，与其他帧一致。
  - 为什么是 `LNV_OK`：这一帧确实没有用 GPU，0 是真实的测量结果；在 App 的统计里，0 表示"空闲帧"，-1 表示"没有测量"，两者要能区分。
  - 实现：公共层在帧的第一次 execute 前才调用 `timing_begin_frame`；没有 execute 的帧，不调用 `timing_begin_frame`、`timing_end_frame` 与 `timing_read`，结果由公共层直接记为 0。
- **各后端怎么实现**：
  - **D3D11**：每帧一个 `D3D11_QUERY_TIMESTAMP_DISJOINT`，各时间戳用 `D3D11_QUERY_TIMESTAMP`。结果用 `GetData(..., D3D11_ASYNC_GETDATA_DONOTFLUSH)` 在帧完成后读取。disjoint 为真时，整帧结果作废。
  - **Vulkan**：每个帧槽一个 `VkQueryPool`（`VK_QUERY_TYPE_TIMESTAMP`），在帧的第一个命令缓冲开头重置。时间戳用 `vkCmdWriteTimestamp`：开始写在 `TOP_OF_PIPE`，结束写在 `BOTTOM_OF_PIPE`。换算用 `timestampPeriod`，并按队列族的 `timestampValidBits` 掩码处理回绕。队列族的 `timestampValidBits` 为 0 时，`timestamp_queries` 报告 false。
  - **Metal**（T2-MTL-01）：用 `MTLCounterSampleBuffer` 在编码器边界采样。这是作用域必须在渲染通道之外的原因。（没有这样做，见下一条。）
- **只能量整帧的设备（2026-12-31 修订，KI-038）**：新能力位 `LNV_GPU_FEAT_FRAME_TIMING (1ULL << 15)` 表示 `lnv_gpu_set_timing` 能用、有整帧的 `gpu_ns`。`timestamp_queries` 的意思不变：作用域也量得到；它为 true 时能力位一定也在。只有能力位的设备上，`lnv_gpu_cmd_begin_timing`、`lnv_gpu_cmd_end_timing` 照样检查配对，但不产生命令，全部计入 `dropped_scopes`。
  - 代价：`LnvApp` 一直开着它。平板（Adreno 650，GLES 3）和手机（Adreno 750，Vulkan）上各开、关三遍 `bench-frame-parts`，每帧差不超过 0.1 毫秒，在两遍之间的误差以内，所以不加开关。
  - **Metal**：帧里第一个命令缓冲的 `GPUStartTime` 到最后一个的 `GPUEndTime`（上屏用的那个不算）。显卡会在上一帧还在着色时就开始算这一帧的顶点，重叠的那一段不算，否则一直忙着的显卡看起来要用两倍时间。macOS 10.15、iOS 10.3 起。
  - **GLES 3**：两个 `GL_TIMESTAMP`（`glQueryCounter`），第一条命令之前一个，交换缓冲之前（或帧尾）`glFlush` 之后一个。ES 上要 `GL_EXT_disjoint_timer_query`，时钟变过（`GL_GPU_DISJOINT_EXT`）的那几帧作废；桌面 3.3 是核心功能。分块渲染的显卡会把命令攒到换目标或更晚才执行，不冲刷就打点，每一帧都是 0.02 毫秒，所以没有作用域。`GL_TIME_ELAPSED` 不能用：Adreno 650 每换一次目标就把各块重算一遍，一帧 20 毫秒的辉光报 100 毫秒（2026-12-31 实测，8 个滤镜通道，1920×1080）。
  - 宿主导入的设备（Metal 的命令缓冲、GL 的上下文是宿主的）没有这个能力位。

#### 后端 SPI（`lunivect/backend/gpu.h`）

- **新命令** `LNV_GPU_CMD_TIMESTAMP`：`struct { uint32_t index; } timestamp;`。公共层保证这条命令只出现在渲染通道之外，`index` 小于本帧 `timing_begin_frame` 给出的数量，并且一帧内每个 `index` 只写一次。
- **接口末尾追加的可选组**：

```c
/* Optional group: GPU timing (RFC-0005). All NULL = the backend must report timestamp_queries = false. */
/* Allocate the per-frame-slot query resources for `count` timestamps (lnv_gpu_set_timing, recovery). */
LnvResult (*timing_create)(void *self, uint32_t count);
void (*timing_destroy)(void *self);
/* Before the first execute of `frame`: reset the slot's queries, begin the D3D11 disjoint query,
 * and write timestamp 0 when the first command buffer starts. Not called for a frame without
 * executes (see "empty frames"). */
LnvResult (*timing_begin_frame)(void *self, uint64_t frame);
/* From end_frame, before completion becomes observable: write the frame's last timestamp (index 1)
 * after all of the frame's work, end the disjoint query. Called only if timing_begin_frame was. */
LnvResult (*timing_end_frame)(void *self, uint64_t frame);
/* Only after `frame` has completed: `count` timestamps in ns from an arbitrary origin, or
 * *out_valid = false when the interval is unusable (disjoint). */
LnvResult (*timing_read)(void *self, uint64_t frame, uint64_t *out_ns, uint32_t count, bool *out_valid);
```

公共层负责作用域的嵌套、标签、丢弃计数、结果历史和帧号映射。时间戳 0 是帧开始，1 是帧结束，作用域从 2 开始成对分配。

### 三、App 的帧统计（`lunivect/app.h`）

- **新字段**：`LnvFrameStats` 末尾追加 `int64_t gpu_time_ns;  /* -1 = not measured (yet) */`。
- **何时打开计时**：设备支持 `timestamp_queries` 时，App 在创建设备后打开计时。
- **结果怎么填**：每次 `begin_frame` 之后，App 读取刚完成的那些帧的 `lnv_gpu_frame_timing`，把 `gpu_ns` 填回对应窗口帧的统计。
  - 多个窗口在同一个 GPU 帧里渲染时，它们拿到的是同一个值。
  - 最近 `frames_in_flight` 帧的结果还没出来，值为 -1。
- **CSV**：`lnv_app_write_frame_stats_csv` 增加 `gpu_time_ns` 列。

## 兼容性

- **追加字段**：
  - `LnvGpuTextureDesc` 有 `size` 首字段，新字段只在 `size` 覆盖时读取，旧程序的二进制行为不变。
  - `LnvGpuTextureRegion`、`LnvFrameStats` 没有 `size` 字段，追加字段会改变布局。在 `0.y` 阶段允许（12-build-test-release §5：`y` 增加可以破坏 API）；源代码方面，用 `memset`/零初始化的调用方不用修改。
- **枚举与 SPI**：`LnvGpuBindingKind` 只追加；SPI 的接口结构有 `size` 首字段，新组追加在末尾。没有实现计时的自定义后端保持 NULL 即可。

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 在 `LnvGpuTextureDesc` 里只加 `array_layers`，用层数 > 1 表示数组 | 1 层的数组（图集刚开始只有一页时）和普通 2D 纹理在着色器里类型不同，视图类型必须由调用方明确决定 |
| 公开底层查询池（`lnv_gpu_query_pool_*`） | 每个用户都要自己处理帧延迟、disjoint、重置和换算；作用域加帧结果已经覆盖了帧统计、基准和性能分析三种用途，以后需要时再加底层接口 |
| 作用域可以放在渲染通道内 | Metal 在 Apple GPU 上只支持编码器边界采样；D3D11、Vulkan 能做，但三个后端会不一致 |
| 标签复制进设备 | 会在稳态帧里分配或拷贝字符串；性能工具的惯例是静态字符串 |

## 测试计划

- **纹理数组**（D3D11/WARP、Vulkan/lavapipe）：
  - Golden：4 层，每层内容不同，着色器按实例采样不同层；
  - 按层 `texture_update` 后回读；
  - 越界的层、维度与绑定种类不匹配、2D_ARRAY 加 RENDER_TARGET（`NOT_IMPLEMENTED`）的错误测试；
  - 设备丢失恢复后，数组纹理仍可用；
  - shaderc 反射 `Texture2DArray` 的自测。
- **计时**：
  - WARP 与 lavapipe 上，`gpu_ns` > 0、作用域单调且嵌套正确、`begin_ns ≤ end_ns`；
  - 只做量级检查：一个 1000 次绘制的作用域耗时大于一个空作用域；
  - `LNV_ERR_BUSY`、`NOT_FOUND`（关闭时、超出历史）、`dropped_scopes`；
  - 渲染通道内调用、未结束的作用域的录制错误；
  - 计时打开时稳态帧零堆分配（计数分配器）；
  - 嵌入模式（Vulkan 宿主报告完成）能读到结果。

  设备不支持时验证 `LNV_ERR_UNSUPPORTED`，不能写成通过。
- **App**：`conformance.app` 新增检查：打开计时的设备上，若干帧之后 `gpu_time_ns` ≥ 0，CSV 有这一列。

## 未决问题

- GPU 与 CPU 时间轴的校准：要不要以及何时加，等 T2-BENCH-02 的需要再定。
- 数组纹理作为渲染目标（给颜色附件加 `layer`）：Render2D 的 GPU 生成图集或离屏图层需要时，另写修订。

## 修订

- 2026-12-04：明确空帧的结果（`LNV_OK`、`gpu_ns = 0`），以及 SPI 在空帧上不调用计时成员。起因是 Neon 实现前的提问。
