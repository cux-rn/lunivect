# RFC-0033 · 每窗口帧率上限、呈现回调与图形管线缓存持久化

- **状态**：Draft（待审定，`T5-OPUS-M`）
- **任务**：`T5-OPUS-M`（Phase 5 / Opus 参考应用工作包 M）
- **起草**：Neon（2026-12-22）
- **关联文档**：`docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md`、`RFC-0001`、`RFC-0003`、`RFC-0005`、`RFC-0021`

> 本文仅为精确 API 与架构契约草案，审定为 `Accepted` 前不编写实现代码。

---

## 1. 背景与目标

桌面工具、播放器、编辑器与高刷屏应用需要三项基础能力：
1. **每窗口帧率上限**：按窗口独立选择跟随显示器刷新率、120、60、30 或自定义 Hz（例如副屏预览窗限 30 fps、主视口跟随 144 Hz 或 60 fps 省电模式）。
2. **呈现回调**：在每帧实际提交呈现完成（以及后端提供硬件显示时间戳时）通知应用，用于音视频同步、自定义遥测与帧节奏诊断。
3. **图形管线缓存持久化**：跨进程启动复用后端编译产物（Vulkan `VkPipelineCache`、D3D12 `ID3D12PipelineLibrary`、GLES3 `glProgramBinary`、Metal `MTLBinaryArchive`），消除首次渲染着色器卡顿；后端不支持时诚实降级。

---

## 2. 公共 API 草案（`@stability experimental`）

### 2.1 每窗口帧率上限（`include/lunivect/app.h`）

```c
typedef uint32_t LnvFrameRateCapMode;
#define LNV_FRAME_RATE_CAP_NONE           0u /* 不额外软件限帧（默认，零开销） */
#define LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY 1u /* 跟随窗口所在显示器的刷新率 */
#define LNV_FRAME_RATE_CAP_FIXED          2u /* 使用自定义目标帧率 custom_fps（如 30/60/120） */

typedef struct LnvFrameRateCap {
    uint32_t size;              /* = sizeof(LnvFrameRateCap) */
    LnvFrameRateCapMode mode;
    float custom_fps;           /* 仅 mode == FIXED 时有效；有限且在 [1.0f, 1000.0f] */
} LnvFrameRateCap;

LNV_INLINE LnvFrameRateCap lnv_frame_rate_cap_default(void)
{
    LnvFrameRateCap c;
    c.size = (uint32_t)sizeof(LnvFrameRateCap);
    c.mode = LNV_FRAME_RATE_CAP_NONE;
    c.custom_fps = 0.0f;
    return c;
}

/* 便捷构造：FOLLOW_DISPLAY 或常见固定档位 30 / 60 / 120 */
LNV_INLINE LnvFrameRateCap lnv_frame_rate_cap_fixed(float fps)
{
    LnvFrameRateCap c = lnv_frame_rate_cap_default();
    c.mode = LNV_FRAME_RATE_CAP_FIXED;
    c.custom_fps = fps;
    return c;
}

/**
 * Set per-window frame rate cap (overrides default LNV_FRAME_RATE_CAP_NONE).
 * @ownership Borrows `window` and `cap` (copied).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, cap->size too small, unknown mode, or invalid custom_fps),
 *         LNV_ERR_PRECONDITION (`window` already destroyed), or LNV_ERR_WRONG_THREAD.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_set_frame_rate_cap(LnvWindow *window, const LnvFrameRateCap *cap);

/**
 * Query the current frame rate cap configured on `window`.
 * @ownership Borrows `window`; writes caller-owned `out_cap` (caller sets `out_cap->size`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (`window` already destroyed),
 *         or LNV_ERR_WRONG_THREAD.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_get_frame_rate_cap(const LnvWindow *window, LnvFrameRateCap *out_cap);
```

- 同步为 `LnvWindowDesc` 尾追加可选字段 `LnvFrameRateCap frame_rate_cap;`（经 `LNV_DESC_HAS` 读取；旧调用方缺省为 `LNV_FRAME_RATE_CAP_NONE`）。
- 若 `mode == FIXED` 且 `custom_fps` 为 NaN / Inf / `< 1.0f` / `> 1000.0f`，返回 `LNV_ERR_INVALID_ARGUMENT` 且**不修改原状态**。
- `FOLLOW_DISPLAY` 在窗口跨屏（`LNV_EVENT_WINDOW_DISPLAY_CHANGED`）或显示模式变化时自动刷新目标周期 `period_ns = (int64_t)(1e9 / (double)refresh_hz + 0.5)`；查询不到刷新率时回退 `60.0f`（不报错）。

### 2.2 呈现回调（`include/lunivect/app.h`）

```c
typedef uint32_t LnvPresentInfoFlags;
#define LNV_PRESENT_INFO_DISPLAY_TIME_VALID (1u << 0) /* actual_display_ns 来自硬件/OS 呈现计时 */
#define LNV_PRESENT_INFO_VRR_ACTIVE         (1u << 1) /* 当前窗口处于已知可变刷新率路径 */
#define LNV_PRESENT_INFO_DROPPED            (1u << 2) /* 后端报告该帧被丢弃/被新帧覆盖 */

typedef struct LnvPresentInfo {
    uint32_t size;                 /* = sizeof(LnvPresentInfo) */
    uint32_t window_id;
    uint64_t frame_number;         /* 与 LnvFrameStats::frame_number 一致（单窗单调递增） */
    int64_t t_submit_end_ns;       /* lnv_gpu_swapchain_present 返回时刻（lnv_time_now_ns 域） */
    int64_t actual_display_ns;     /* 仅 flags & DISPLAY_TIME_VALID 时有效；否则 -1 */
    int64_t refresh_period_ns;     /* 目标或当前显示器刷新周期；未知时 0 */
    uint32_t flags;                /* LnvPresentInfoFlags */
} LnvPresentInfo;

typedef void (*LnvPresentCallback)(const LnvPresentInfo *info, void *user);

/**
 * Register or clear (callback == NULL) the per-window present notification callback.
 * Invoked synchronously on the app thread immediately after `lnv_gpu_swapchain_present` returns
 * (or when retired frame feedback arrives on backends that support deferred timestamps).
 * Re-entrancy: calling `lnv_window_destroy` / `lnv_window_set_present_callback` inside the
 * callback follows `LnvApp`'s existing `app->depth` deferred-destroy rules.
 * @ownership Borrows `window` and `user`; `info` is valid only for the duration of the call.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (`window` already destroyed),
 *         or LNV_ERR_WRONG_THREAD.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_set_present_callback(LnvWindow *window,
                                                  LnvPresentCallback callback,
                                                  void *user);
```

- 回调签名仅在 `callback != NULL` 时调用；`actual_display_ns` 未知时必须填 `-1` 且不置位 `LNV_PRESENT_INFO_DISPLAY_TIME_VALID`，**严禁**拿 `t_submit_end_ns` 冒充实际显示时刻。
- `LnvWindow` 销毁时立即清除回调指针，确保销毁后不再触发。

### 2.3 图形管线缓存持久化（`include/lunivect/gpu.h` + `include/lunivect/app.h` 可选文件便利层）

在 `gpu.h` 新增能力位（紧接 `RFC-0030` 的 `(1ULL << 13)`）：

```c
/** Persistent pipeline binary cache supported (RFC-0033 §2.3). @stability experimental */
#define LNV_GPU_FEATURE_PIPELINE_CACHE (1ULL << 14)

/** Hard upper bound for untrusted serialized pipeline cache blobs (64 MiB). */
#define LNV_GPU_PIPELINE_CACHE_MAX_BYTES (64u * 1024u * 1024u)

typedef struct LnvGpuPipelineCacheBlob {
    uint32_t size;          /* = sizeof(LnvGpuPipelineCacheBlob) */
    const void *data;       /* borrowed initial cache container bytes; NULL = start empty */
    size_t byte_size;       /* <= LNV_GPU_PIPELINE_CACHE_MAX_BYTES */
} LnvGpuPipelineCacheBlob;

LNV_INLINE LnvGpuPipelineCacheBlob lnv_gpu_pipeline_cache_blob_default(void)
{
    LnvGpuPipelineCacheBlob b;
    b.size = (uint32_t)sizeof(LnvGpuPipelineCacheBlob);
    b.data = NULL;
    b.byte_size = 0;
    return b;
}

typedef struct LnvGpuPipelineCacheBuffer {
    uint32_t size;                  /* = sizeof(LnvGpuPipelineCacheBuffer) */
    void *data;                     /* owned container bytes; NULL when empty */
    size_t byte_size;
    const LnvAllocator *allocator;  /* allocator used to allocate `data`, for release */
} LnvGpuPipelineCacheBuffer;
```

在 `LnvGpuDeviceDesc` 尾追加（经 `LNV_DESC_HAS` 读取；默认 `NULL`，零开销）：
- `const LnvGpuPipelineCacheBlob *initial_pipeline_cache;`（仅在 `lnv_gpu_device_create` 调用期间借用，不保留指针）。
- 若 `data == NULL && byte_size > 0` 或 `blob->size < sizeof(LnvGpuPipelineCacheBlob)`：返回 `LNV_ERR_INVALID_ARGUMENT`。
- 若 `data != NULL` 但 `byte_size > LNV_GPU_PIPELINE_CACHE_MAX_BYTES`、容器头校验失败、版本/驱动/设备/架构不匹配或损坏：**忽略旧缓存、记 `warn` 日志并从空缓存启动**，绝不让 `lnv_gpu_device_create` 失败。

新增函数（`include/lunivect/gpu.h`）：

```c
/**
 * Serialize the device's pipeline cache into a versioned, checksummed container owned by the caller.
 * Uses `alloc` (or the device's `LnvContext` allocator when NULL).
 * Returns LNV_ERR_UNSUPPORTED if `LNV_GPU_FEATURE_PIPELINE_CACHE` is not set.
 * @ownership Writes newly allocated buffer to `*out_buf`; release with `lnv_gpu_pipeline_cache_free(out_buf)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @thread device thread
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_device_export_pipeline_cache(LnvGpuDevice *device,
                                                       const LnvAllocator *alloc,
                                                       LnvGpuPipelineCacheBuffer *out_buf);

/**
 * Release a buffer returned by `lnv_gpu_device_export_pipeline_cache` and zero the struct.
 * Accepts NULL and a zeroed buffer.
 * @ownership Consumes `buf->data` via `buf->allocator`.
 * @return None.
 * @thread any-thread (allocator must match cross-thread rules)
 * @stability experimental
 */
LNV_API void lnv_gpu_pipeline_cache_free(LnvGpuPipelineCacheBuffer *buf);
```

在 `LnvAppDesc` 尾追加可选便捷字段（详见 `OQ-2`）：
- `const char *pipeline_cache_path;`（UTF-8，默认 `NULL` = 不读不写、零 IO；非 `NULL` 时在 `lnv_app_create` 读取并传入 `initial_pipeline_cache`，在 `lnv_app_destroy` 原子写出临时文件后 rename 覆盖；读写失败仅记 `warn` 不阻断启动/退出）。

---

## 3. 帧率上限与 VSync、可变刷新率（VRR）的配合

| `present_mode` | 硬件/OS 行为 | `NONE`（默认） | `FOLLOW_DISPLAY` | `FIXED(fps)`（如 30/60/120） |
| :--- | :--- | :--- | :--- | :--- |
| **`FIFO`**（传统 VSync，始终支持） | 交换链阻塞至下一次 vblank，绝不撕裂 | 仅由 vblank 节拍限制（零软件等待） | 目标周期 = 显示器周期；若窗口与主循环共用阻塞，仅按软件 `next_due_ns` 兜底避免无交换链等待时狂转 | 当 `custom_fps < refresh_hz` 时，`LnvApp` 按每窗口 `next_due_ns` 推迟该窗渲染（不阻塞其他高刷窗口！）；当 `custom_fps >= refresh_hz` 时实际帧率仍被 vblank 封顶于 `refresh_hz`（不报错误） |
| **`MAILBOX`**（最新帧覆盖，不撕裂） | `present` 不阻塞于 vblank，可能空跑高功耗 | 无额外限帧 | 软件 `next_due_ns` 将提交速率压至 `refresh_hz`，消除无效帧功耗 | 精确按 `1e9 / custom_fps` 节奏调度，保持低输入延迟同时不浪费 GPU |
| **`IMMEDIATE`**（无 VSync，可撕裂） | `present` 立即返回 | 无额外限帧 | 按 `refresh_hz` 软件限帧 | 按 `custom_fps` 软件限帧；在支持 `ALLOW_TEARING` 的设备上配合 VRR 窗口避免撞上固定刷新边界 |
| **VRR（G-Sync / FreeSync / Adaptive Sync / ProMotion）** | 显示器在 `[min_hz, max_hz]` 内随 `present` 动态调刷新 | 以渲染速度驱动刷新 | 目标 = `max_hz`（`refresh_rate`）；推荐略低于 `max_hz` 的应用自选 `FIXED`（如 144 Hz 屏设 `141`）防止顶破 VRR 上限退回固定 FIFO 延迟 | `LnvApp` 以单调时钟 `lnv_time_now_ns()` 驱动每窗口 `next_due_ns`：若本次准时唤醒则 `next_due_ns += period_ns`（累积防漂移），若已滞后超过 1 个周期则重置为 `now + period_ns`（防止补帧风暴）；`LNV_PRESENT_INFO_VRR_ACTIVE` 仅在后端可确认时置位，否则为 0 |

**多窗口调度原则**：
- 每个 `LnvWindow` 独立维护 `next_due_ns` 与 `last_present_ns`；一个限 30 fps 的副屏窗口未到期时只跳过该窗口，**绝不**拖慢或 `sleep` 阻塞另一个 120 fps 主窗口。
- `LnvApp` 主循环用所有“有待渲染且被限帧推迟的窗口”的最小 `next_due_ns` 作为 `wait_event` 超时上限，不使用忙等自旋（`ON_DEMAND` 无脏帧时仍完全休眠，空闲 CPU/GPU 为零）。

### 3.2 各平台呈现回调与限帧实现差异及能力边界

| 平台 / 后端 | 软件帧率上限 | `actual_display_ns`（`DISPLAY_TIME_VALID`） | `VRR_ACTIVE` / `DROPPED` | 做不到的地方 |
| :--- | :--- | :--- | :--- | :--- |
| Windows / D3D11、D3D12 | `LnvApp` 单调时钟 `next_due_ns` | `IDXGISwapChain::GetFrameStatistics`（仅在硬件翻页且时钟映射校验有效时置位；否则 `-1`） | 仅在 `ALLOW_TEARING` 且非独占全屏确认时上报 `VRR_ACTIVE`；合成桌面（DWM）下一般为 `0` | 无法区分 DWM 内部是否实际跳帧；`FIFO` 下高于屏幕刷新率仍被 vblank 封顶 |
| Windows / Linux / Android（Vulkan） | 同上 | 首版仅在扩展 `VK_GOOGLE_display_timing` 可用时回填（否则 `-1`，绝不拿 `t_submit_end_ns` 冒充） | 无通用标准查询时保持 `0`；丢帧仅在 `VK_EXT_present_wait`/驱动反馈确认时置位 | 多数桌面驱动无 `VK_GOOGLE_display_timing`；Android 真机与模拟器行为差异须分别标明 |
| Linux / X11、Wayland（GLES3） | 同上 | 仅当 `EGL_CHROMIUM_sync_control` / `wp_presentation` 提供真实硬件时间戳时置位（否则 `-1`） | 一般保持 `0` | 缺少跨合成器统一 VRR 状态查询；X11/Wayland 合成器自身节奏可能额外引入 1 帧缓冲 |
| macOS / iOS（Metal） | 同上（另可对接 `CAMetalDisplayLink` 后续评估） | 首版使用 `MTLDrawable::addPresentedHandler` 的 `presentedTime`（转换为 `lnv_time_now_ns` 域，否则 `-1`） | 仅在 macOS ProMotion 可确认时上报；丢帧按 `presentedTime == 0.0` 置 `DROPPED` | 无真机硬件时只能靠 CI 编译/软件验证，不得宣称真机 VRR 实测通过 |
| Android（Surface / GameActivity） | 同上 | `AChoreographer` / `VK_GOOGLE_display_timing`（不可用时 `-1`） | 保持 `0` | 受系统热节流与 `FrameRate` 投票影响，固定高帧率不保证持续达成 |

---

## 4. 管线缓存容器格式、校验与不可信输入防护

管线缓存文件属于**不可信外部输入**（可能被截断、磁盘损坏、跨机器同步、驱动升级后失效或被恶意篡改）。

### 4.1 固定小端容器头（128 字节）

| 偏移 | 长度 | 字段 | 说明 |
| ---: | ---: | :--- | :--- |
| `0` | 8 | `magic` | `"LNVPCH01"` |
| `8` | 4 | `header_size` | 固定 `128u` |
| `12` | 4 | `format_version` | `1u`（不等则整份丢弃） |
| `16` | 4 | `backend` | `LnvGpuBackend`（如 Vulkan/D3D12/GLES3/Metal） |
| `20` | 4 | `arch_abi` | `sizeof(void*)` + 端序 + CPU 架构编码（防 32/64 位或 x64/arm64 混用） |
| `24` | 4 | `vendor_id` | GPU `vendor_id` |
| `28` | 4 | `device_id` | GPU `device_id` |
| `32` | 16 | `driver_uuid` | 后端原生 UUID（Vulkan `pipelineCacheUUID`；其他后端填驱动版本号哈希） |
| `48` | 16 | `driver_ver_hash` | `driver_version` 字符串的截断哈希 |
| `64` | 16 | `engine_abi_hash` | Lunivect 管线布局版本 + 着色器格式标识哈希 |
| `80` | 8 | `payload_size` | 负载字节数（严格 `<= LNV_GPU_PIPELINE_CACHE_MAX_BYTES - 128`） |
| `88` | 32 | `payload_sha256` | 对负载 `[128, 128 + payload_size)` 的 SHA-256 摘要（或见 `OQ-3`） |
| `120` | 8 | `reserved` | 必须为 `0` |

### 4.2 校验与原子写回规则

1. **尺寸与整数溢出**：读取文件前先 `fstat`/检查大小，超过 `LNV_GPU_PIPELINE_CACHE_MAX_BYTES` 直接拒读并记 `warn`；文件实际长度必须精确等于 `128 + payload_size`（用溢出检查加法计算）。
2. **全字段精确匹配**：`magic`、`header_size`、`format_version`、`backend`、`arch_abi`、`vendor_id`、`device_id`、`driver_uuid`、`driver_ver_hash`、`engine_abi_hash`、`reserved == 0`、`payload_sha256` 任意一项不符，立即丢弃缓存并从空缓存创建（后端驱动更新或换显卡时**自动作废**）。
3. **传给驱动仍作不可信输入处理**：即使容器校验通过，若后端 API（如 `vkCreatePipelineCache` / `CreatePipelineLibrary` / `glProgramBinary` / `MTLBinaryArchive`）返回失败或拒绝单个管线项，后端必须静默退回正常编译路径并清空内部脏缓存重建。
4. **原子持久化**：导出时先写同目录临时文件 `<path>.tmp.<pid>`（权限 `0600`），`flush` 后原子 `rename` 覆盖目标文件，失败则删除临时文件且不破坏旧缓存。
5. **模糊测试**：实现 PR 必须新增 `fuzz_pipeline_cache`（解析容器头、尺寸边界、摘要验证），接入 `ci.yml` 的 fuzz 冒烟矩阵。

### 4.3 各后端映射

| 后端 | 原生对象 | `LNV_GPU_FEATURE_PIPELINE_CACHE` | 说明 |
| :--- | :--- | :--- | :--- |
| Vulkan | `VkPipelineCache`（`vkCreatePipelineCache` / `vkGetPipelineCacheData`） | 支持（1） | `driver_uuid` 直接填 `VkPhysicalDeviceProperties::pipelineCacheUUID` |
| D3D12 | `ID3D12PipelineLibrary`（`ID3D12Device1::CreatePipelineLibrary` / `Serialize`） | 支持（设备支持 `ID3D12Device1` 时） | 仅按驱动/设备/PSO 名称匹配，失败单 PSO 回退普通创建 |
| Metal | `MTLBinaryArchive`（macOS 11+ / iOS 14+） | 支持（运行时检查可用性） | macOS 10.15 以下诚实保持为 `false` |
| GLES3 | `glProgramBinary` / `GL_NUM_PROGRAM_BINARY_FORMATS` | 条件支持（格式数 `> 0` 时） | 以 `program_key + GL_BINARY_FORMAT` 索引，`glLinkProgram` 失败回退源码编译 |
| D3D11 | 无标准跨运行管线二进制序列化 API | `false` | 诚实上报不支持，导出返回 `LNV_ERR_UNSUPPORTED` |

---

## 5. 零开销保证（未使用时）

1. **默认 `LNV_FRAME_RATE_CAP_NONE`**：主循环不读取额外时钟、不设置额外 `wait_event` 超时、不提高 OS 计时器分辨率（绝不全局调用 `timeBeginPeriod(1)`）、不创建线程或堆分配。
2. **未注册 `LnvPresentCallback`**：热路径仅做一次 `if (w->present_cb != NULL)` 空指针判断，不构造 `LnvPresentInfo`、不查询额外呈现计时扩展。
3. **未配置 `initial_pipeline_cache` 且 `pipeline_cache_path == NULL`**：不创建管线缓存文件/目录、不分配缓存缓冲、不做磁盘 IO、不计算哈希（Vulkan 仅在应用传入缓存或调用导出时创建 `VkPipelineCache` 对象）。

---

## 6. 验证计划

- Host/unit：容器头解析与篡改/截断/跨驱动/跨设备/超限字节丢弃；`fuzz_pipeline_cache`；`LnvFrameRateCap` 非法参数（NaN/Inf/0/1001）不改原状态；虚拟时钟多窗口独立限帧（30 fps 窗不阻塞 120 fps 窗，空闲零 CPU）。
- GPU 后端：Vulkan / D3D12 / GLES3 / Metal 分别测试导出 → 重建设备载入 → 再次创建管线无错误；损坏字节载入后不崩且正常渲染；D3D11 诚实返回 `LNV_ERR_UNSUPPORTED`。
- App：注册/清除呈现回调、回调内销毁窗口不崩溃、`actual_display_ns == -1` 时不置位 `DISPLAY_TIME_VALID`。

---

## 7. 开放问题（最多 3 个，待 Claude 审定）

- **OQ-1**：`LnvWindow` 限帧在 `FIFO` 且 `custom_fps` 与 `refresh_hz` 接近但不整除（如 120 Hz 屏设 90 fps）时，是否允许软件仅按 `next_due_ns` 节拍（实际由 vblank 吸附）？
  - A（推荐）：允许，明确文档说明 `FIFO` 受 vblank 量化；需平滑 90 fps 时推荐 `MAILBOX` 或 VRR。
  - B：自动切换交换链 `present_mode`（不推荐，会违背调用方显式指定并影响撕裂/延迟契约）。
- **OQ-2**：管线缓存文件读写放在哪一层？
  - A（推荐）：`gpu.h` 只做纯内存容器序列化/反序列化（零文件系统依赖），在 `LnvAppDesc::pipeline_cache_path` 提供原子文件读写便利封装（失败仅 `warn`）。
  - B：直接在 `gpu.h` 提供 `lnv_gpu_device_load/save_pipeline_cache_file`。
- **OQ-3**：容器摘要使用哪个算法？
  - A（推荐）：复用仓库或极简自包含 SHA-256（防碰撞与恶意拼接，无新增依赖）。
  - B：仅用 CRC32C（只防偶然损坏，不防篡改）。
