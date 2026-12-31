# RFC-0033 · 每窗口帧率上限与呈现回调

- **状态**：Accepted（2026-12-22，Claude；PR #405）
- **任务**：`T5-OPUS-M`（Phase 5 / Opus 参考应用工作包 M）
- **起草**：Neon（2026-12-22）；审定：Claude（2026-12-22）
- **实现顺序**：`T5-PERF-07`（Windows 高精度计时器修复，[`KI-1112`](../known-issues/KI-1112.md)）→ 每窗口帧率上限 → 呈现回调
- **关联文档**：`docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md`、`RFC-0001`、`RFC-0003`、`RFC-0005`、`RFC-0021`

> 本文仅定案每窗口帧率上限与呈现回调；原草案中的图形管线缓存持久化已拆出（见 §6）。审定通过，后续按实现顺序分 PR 落地。

---

## 1. 背景与目标

桌面工具、播放器、编辑器与高刷屏应用需要两项基础能力：
1. **每窗口帧率上限**：按窗口独立选择不限帧、跟随显示器刷新率或自定义固定帧率（如 30 / 60 / 120 fps）。
2. **呈现回调**：按帧号顺序、每帧恰好一次通知应用实际呈现结果（后端提供硬件显示时间戳时回填，否则为 `-1`），用于音视频同步与帧节奏诊断。

---

## 2. 公共 API（`@stability experimental`）

### 2.1 每窗口帧率上限（`include/lunivect/app.h`）

依 2026-12-21 `A1` 定案，不得将带 `size` 的可扩展结构体按值内嵌进 `stable` 结构体（`LnvWindowDesc`），因此采用扁平标量参数与尾部标量字段：

```c
typedef uint32_t LnvFrameRateCapMode;
#define LNV_FRAME_RATE_CAP_NONE           0u /* 不额外软件限帧（默认，零开销） */
#define LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY 1u /* 跟随窗口所在显示器的刷新率 */
#define LNV_FRAME_RATE_CAP_FIXED          2u /* 使用自定义目标帧率 fps（有限且 [1.0f, 1000.0f]） */

/**
 * Set per-window frame rate cap (overrides default LNV_FRAME_RATE_CAP_NONE).
 * When `mode != LNV_FRAME_RATE_CAP_FIXED`, `fps` is ignored.
 * On FIFO swapchains, non-divisible targets (e.g. 90 fps on 120 Hz) snap to the
 * nearest vblank via predicted presentation time (OQ-1 = A).
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, unknown mode, or invalid `fps` when FIXED),
 *         LNV_ERR_PRECONDITION (`window` already destroyed), or LNV_ERR_WRONG_THREAD.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_set_frame_rate_cap(LnvWindow *window,
                                                LnvFrameRateCapMode mode,
                                                float fps);

/**
 * Query the current frame rate cap configured on `window`.
 * @ownership Borrows `window`; writes non-NULL `out_mode` and/or `out_fps`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL `window`, or both outputs NULL),
 *         LNV_ERR_PRECONDITION (`window` already destroyed), or LNV_ERR_WRONG_THREAD.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_frame_rate_cap(const LnvWindow *window,
                                            LnvFrameRateCapMode *out_mode,
                                            float *out_fps);
```

- 在 `LnvWindowDesc` 尾部追加两个可选标量字段（经 `LNV_DESC_HAS` 读取；旧调用方缺省为 `LNV_FRAME_RATE_CAP_NONE` 与 `0.0f`）：
  ```c
  LnvFrameRateCapMode frame_rate_cap_mode;
  float frame_rate_cap_fps;
  ```
- `mode != LNV_FRAME_RATE_CAP_FIXED` 时忽略 `fps`；`mode == LNV_FRAME_RATE_CAP_FIXED` 且 `fps` 为 NaN / Inf / `< 1.0f` / `> 1000.0f` 时返回 `LNV_ERR_INVALID_ARGUMENT` 且**不修改原状态**。
- `FOLLOW_DISPLAY` 在窗口跨屏（`LNV_EVENT_WINDOW_DISPLAY_CHANGED`）或显示模式变化时自动刷新目标周期 `period_ns = (int64_t)(1e9 / (double)refresh_hz + 0.5)`；查询不到刷新率时回退 `60.0f`（不报错）。

### 2.2 呈现回调（`include/lunivect/app.h`）

```c
typedef uint32_t LnvPresentInfoFlags;
#define LNV_PRESENT_INFO_DISPLAY_TIME_VALID (1u << 0) /* actual_display_ns 来自硬件/OS 呈现计时 */
#define LNV_PRESENT_INFO_DROPPED            (1u << 1) /* 后端报告该帧被丢弃或被新帧覆盖 */

typedef struct LnvPresentInfo {
    uint32_t size;                 /* = sizeof(LnvPresentInfo) */
    uint32_t window_id;
    uint32_t flags;                /* LnvPresentInfoFlags */
    uint32_t reserved;             /* 必须为 0；消除尾部填充 */
    uint64_t frame_number;         /* 与 LnvFrameStats::frame_number 一致（单窗单调递增） */
    int64_t t_submit_end_ns;       /* lnv_gpu_swapchain_present 返回时刻（lnv_time_now_ns 域） */
    int64_t actual_display_ns;     /* 仅 flags & DISPLAY_TIME_VALID 时有效；否则 -1 */
    int64_t refresh_period_ns;     /* 目标或当前显示器刷新周期；未知时 0 */
} LnvPresentInfo;
```

- **零尾部填充**：`flags` 位于 `window_id` 之后并配 `reserved`，各字段自然对齐（总长 `48` 字节，无内部/尾部填充）；实现头须附 `_Static_assert(sizeof(LnvPresentInfo) == 48u, ...)`（及 `offsetof` 校验），避免日后尾追加 `uint32_t` 落入旧 `sizeof` 导致 `LNV_DESC_HAS` 误判。
- 已移除 `LNV_PRESENT_INFO_VRR_ACTIVE`：DXGI、Wayland 与 Metal 均无可靠的“当前是否处于 VRR”查询接口（`ALLOW_TEARING` 仅代表允许撕裂，不代表正在 VRR）。

```c
typedef void (*LnvPresentCallback)(const LnvPresentInfo *info, void *user);

/**
 * Register or clear (callback == NULL) the per-window present notification callback.
 * Invoked on the app thread strictly once per presented frame, in ascending `frame_number` order.
 * Backends without deferred timestamps invoke right after `lnv_gpu_swapchain_present` returns
 * with `actual_display_ns = -1`; backends with deferred timestamps invoke when feedback arrives
 * (or after the ON_DEMAND idle wait cap expires, with `actual_display_ns = -1`).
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

- **严格语义**：
  1. **每帧恰好一次、按 `frame_number` 递增**：无延迟时间戳的后端在 `present` 返回后立即回调（`actual_display_ns = -1`，不置 `DISPLAY_TIME_VALID`）；有延迟反馈的后端在结果到达时回调。同一帧绝不回调两次。
  2. **空闲送达上限（`ON_DEMAND`）**：注册了回调且仍有待决呈现反馈时，主循环 `wait_event` 等待上限为 `min(4 * 显示器刷新周期, 100 ms)`（周期取窗口所在显示器，与限帧周期无关；依据：实测 `Present` 返回后约 2 个周期上屏、`GetFrameStatistics` 再晚约 1 个周期报告，共约 3 个周期，取 4 个周期留余量；见 `docs/decisions/2026-12-22-T5-OPUS-M-present-deadline.md`）；超时仍无结果时以 `actual_display_ns = -1`（无 `DISPLAY_TIME_VALID`）回调并清理该帧待决记录。未注册回调时**不增加任何唤醒**。
  3. **线程与队列上限（Metal）**：`MTLDrawable::addPresentedHandler` 在系统线程执行，必须只写入固定容量（`64` 项）的无锁/短锁有界队列，再由应用线程按 `frame_number` 顺序送达；队列溢出时丢弃最老尚未送达反馈的硬件时间戳、记溢出计数，并由应用线程对该 `frame_number` 以 `actual_display_ns = -1` 补发一次，确保“每帧恰好一次且有序”。
  4. **与 `lnv_app_frame_stats` 的分工**：二者共享单窗单调递增的 `frame_number` 用于关联；`LnvPresentCallback` 只承载提交结束时刻、实际显示时刻、刷新周期与丢弃/有效标志，不重复 `LnvFrameStats` 已有的各阶段耗时统计。
  5. **销毁保证**：`LnvWindow` 销毁时立即清空回调指针并丢弃该窗待决队列，销毁后不再触发。

### 2.3 交换链呈现反馈（`include/lunivect/gpu.h`，Claude 2026-12-22 审定）

为让 `LnvApp` 将后端硬件显示时刻关联到 `frame_number` 并在有界队列中按序送达，`gpu.h` 增加以下 `@stability experimental` 接口（计数由公共层 `src/gpu/common/swapchain.c` 统一维护，各后端不重复计数）：

```c
#define LNV_GPU_PRESENT_FEEDBACK_DROPPED (1u << 0)

/** When a presented image appeared on the display. Array element, no `size`. @stability experimental */
typedef struct LnvGpuPresentFeedback {
    uint64_t present;      /* lnv_gpu_swapchain_present_count right after that present */
    int64_t display_ns;    /* lnv_time_now_ns domain; -1 = not known */
    uint32_t flags;        /* LNV_GPU_PRESENT_FEEDBACK_DROPPED */
    uint32_t reserved;     /* 0 */
} LnvGpuPresentFeedback;

/* Successful presents since the swapchain was created; resizing does not reset it. */
LNV_API uint64_t lnv_gpu_swapchain_present_count(const LnvGpuSwapchain *swapchain);
/* Off by default. LNV_ERR_UNSUPPORTED where the backend has no display times. */
LNV_API LnvResult lnv_gpu_swapchain_set_present_feedback(LnvGpuSwapchain *swapchain, bool enabled);
/* Takes up to `capacity` results in ascending `present` order; never blocks. Returns how many. */
LNV_API uint32_t lnv_gpu_swapchain_poll_present_feedback(LnvGpuSwapchain *swapchain,
                                                         LnvGpuPresentFeedback *out, uint32_t capacity);
```

- **早帧补发规则**：收到第 `N` 次呈现的反馈即保证序号 `< N` 且尚无结果的呈现不会再收到硬件反馈；`LnvApp` 立即以 `actual_display_ns = -1`（无 `DISPLAY_TIME_VALID`）按序补发这些早帧，无需等待超时。
- **DXGI（D3D11 / D3D12）**：仅对翻转模型（flip-model）窗口化交换链启用；使用 `SyncQPCTime`、`SyncRefreshCount` 与 `PresentRefreshCount` 换算到该帧显示时刻（同一 QPC 时钟域），处理 `DXGI_ERROR_FRAME_STATISTICS_DISJOINT` 与 `ResizeBuffers` 后的基线重置。DirectComposition 交换链按实测结果处理（拿不到统计时返回 `LNV_ERR_UNSUPPORTED`）。
- **Metal**：`MTLDrawable::addPresentedHandler` 写入引用计数的 64 项线程安全有界队列（避免 `swapchain_destroy` 后悬空），`presentedTime <= 0.0` 时置 `LNV_GPU_PRESENT_FEEDBACK_DROPPED`。
- **Vulkan（第一版）**：返回 `LNV_ERR_UNSUPPORTED`，实测可用性见 §3.3。

---

## 3. 帧率上限与预测上屏时间调度

### 3.1 按预测上屏时间判定（`next_target_ns`）

在 `FIFO` 下，120 Hz 屏限 60 fps 时周期恰为两个 vblank。若仅拿未与 vblank 对齐的软件时钟 `next_due_ns` 判断，几微秒抖动就会让某帧跨过 vblank，导致间隔变成 `1, 3, 2, 2...` 的卡顿。因此每个窗口维护 `next_target_ns`（目标上屏时间）：

- 本帧的预测上屏时间为 `t + refresh_ns`（其中 `t = lnv_time_now_ns()`，`refresh_ns` 为显示器刷新周期，未知时取 `period_ns`）。
- 仅当 `t + refresh_ns >= next_target_ns - refresh_ns / 2` 时才允许开始本帧；开始后推进 `next_target_ns += period_ns`。
- 若已落后超过一个周期（`t + refresh_ns > next_target_ns + period_ns`），从当前时刻重新锚定 `next_target_ns`，避免补帧风暴。
- 不能整除时（如 120 Hz 屏设 90 fps），同一规则自动吸附到最近 vblank，帧间隔在 1 与 2 个 vblank 间交替（**OQ-1 = A，已批准**；须在头文件注释中写明）。
- **`LnvAppFrame::present_time_ns` 与 UI 动画采样时间**使用该 `next_target_ns` 目标上屏时间，保证限帧后的动画步长均匀。
- **推迟时机在采样输入之前**，避免增加输入延迟。
- **两种例外**：
  1. 系统拖动缩放期间不限帧（PR #402 要求每次尺寸变化都绘制）；
  2. `lnv_app_poll` 绝不睡眠，未到时间的窗口直接跳过。

### 3.2 不同 `present_mode` 与多窗口行为

| `present_mode` | `NONE`（默认） | `FOLLOW_DISPLAY` | `FIXED(fps)` |
| :--- | :--- | :--- | :--- |
| **`FIFO`** | 仅受 vblank 节拍限制 | 按显示器周期 `next_target_ns` 锚定 | `fps < refresh_hz` 时按 `next_target_ns` 推迟；`fps >= refresh_hz` 时仍被 vblank 封顶（不报错） |
| **`MAILBOX`** | 无额外限帧 | 将提交速率压至 `refresh_hz`，消除无效帧功耗 | 按 `1e9 / fps` 节奏调度，兼顾低延迟与低功耗 |
| **`IMMEDIATE`** | 无额外限帧 | 按 `refresh_hz` 软件限帧 | 按 `fps` 软件限帧 |

**多窗口调度约束**：当前 `src/app/app.c:1876` 起的主循环逐个等待各窗口交换链，因此两个 `FIFO` 窗口在不同刷新率屏幕上仍会互相影响；本 RFC **仅承诺**：被限帧推迟的窗口不会让主循环额外等待（未到时间的窗口直接跳过，主循环以“待渲染且被推迟的窗口”的最小到期时间作为 `wait_event` 超时上限，不使用忙等自旋）。

### 3.3 各平台呈现反馈表（第一版范围）

第一版仅实现 **DXGI（D3D11/D3D12）** 与 **Metal**；Vulkan（第一版）及其他路径一律返回 `actual_display_ns = -1`（不置 `DISPLAY_TIME_VALID`）。

> **2026-12-31 修订（`KI-2275`）：Android 也实现了。** Vulkan 用 `VK_GOOGLE_display_timing`，GLES 3 用 `EGL_ANDROID_get_frame_timestamps`；两台测试设备都有。时间是 `CLOCK_MONOTONIC`，就是 `lnv_time_now_ns` 的那一个。Android 的 `libvulkan` 要等后面又交了五帧才说一帧的时间（AOSP `swapchain.cpp` 的 `MIN_NUM_FRAMES_AGO`），所以：动画停下时最后几帧得不到时间；§2.2 的等待上限从**最后**一帧算起，后面还在来帧时，一帧最多等到它后面第十帧。没有扩展的仍然返回 `LNV_ERR_UNSUPPORTED`。桌面的 Vulkan 不接：它的时钟是不是这一个没有核对过。

| 平台 / 后端 | `actual_display_ns` 来源 | 第一版状态与注意事项 | 官方文档 |
| :--- | :--- | :--- | :--- |
| Windows / D3D11、D3D12 | `IDXGISwapChain::GetFrameStatistics` | **实现**。适用于**翻转模型（flip-model）**窗口化交换链（不要求独占全屏）；窗口化位块传输（bitblt）模型返回全 0。需处理 `DXGI_ERROR_FRAME_STATISTICS_DISJOINT`（首次调用/电源或显示模式切换时重置基线并重查刷新率），并用 `IDXGISwapChain::GetLastPresentCount` 映射至 `frame_number`。DirectComposition 交换链（RFC-0030）实测有效（Windows 11、165 Hz：D3D11 与 D3D12 均为 15/15 有效且 `resize` 后计数连续）。 | [GetFrameStatistics](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getframestatistics) · [GetLastPresentCount](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getlastpresentcount) · [DXGI_ERROR](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-error) |
| Windows / Linux / Android（Vulkan） | `VK_EXT_present_timing` 或 `VK_GOOGLE_display_timing` | **第一版返回 `LNV_ERR_UNSUPPORTED`**（按 2026-12-22 审定仅调查可用性，后续再决定是否接入）。实测结果：Windows 11（NVIDIA GeForce RTX 4070 Laptop GPU，Vulkan 1.4.357，驱动 621.47）暴露 `VK_EXT_present_timing`（rev 3），无 `VK_GOOGLE_display_timing`；Android 13 平板（Adreno 650）与 Android 16 手机（Adreno 750）的 `/system/lib64/libvulkan.so` 静态符号均包含 `VK_GOOGLE_display_timing`（`vkGetRefreshCycleDurationGOOGLE` / `vkGetPastPresentationTimingGOOGLE`），未见 `VK_EXT_present_timing`（仅静态检查，未在运行时向设备枚举确认）。注：`VK_KHR_present_wait` 仅用于等待呈现完成，不提供显示时间戳或丢帧报告。 | [VK_EXT_present_timing](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_present_timing.html) · [VK_KHR_present_wait](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_present_wait.html) · [VK_GOOGLE_display_timing](https://docs.vulkan.org/refpages/latest/refpages/source/VK_GOOGLE_display_timing.html) |
| macOS / iOS（Metal） | `MTLDrawable::addPresentedHandler` 的 `presentedTime`（转换至 `lnv_time_now_ns` 域） | **实现**。回调在系统线程触发，须入有界队列（64 项）由应用线程按序送达；`presentedTime == 0.0` 置 `LNV_PRESENT_INFO_DROPPED`。未在真机验证时不得宣称真机通过。 | [addPresentedHandler(_:)](https://developer.apple.com/documentation/metal/mtldrawable/addpresentedhandler(_:)) |
| Linux / Wayland（GLES3 / EGL） | `wp_presentation`（`presentation-time` 协议） | **未实现**（第一版不自接协议，一律返回 `-1`）。 | [presentation-time](https://wayland.app/protocols/presentation-time) |
| Linux / X11（GLES3 / EGL）及其他后端 | 无统一标准反馈 | **未实现**（第一版一律返回 `-1`）。 | — |

---

## 4. Windows 计时器分辨率与前置任务（`T5-PERF-07`）

> 修正原草案中“不提高 OS 计时器分辨率”的不实表述。

SDL3 在 Windows 初始化时默认无条件调用 `timeBeginPeriod(1)`（`third_party/SDL3` `SDL_timer.c:574-590`）；实测（Windows 11）：`SDL_Init` 前 `Sleep(1)` 平均 15.47 ms，之后降至 1.21 ms，设 `SDL_HINT_TIMER_RESOLUTION="0"` 后恢复至 15.61 ms。当前每个 Lunivect 程序全生命周期都在占用 1 ms 系统计时器（已登记为 [`KI-1112`](../known-issues/KI-1112.md)）。

但单独关闭 `timeBeginPeriod(1)` 会让 `SDL_WaitEventTimeout`（内部 `WIN_WaitEventTimeout` 使用毫秒超时）误差升至 ~15.6 ms。因此**先于限帧实现**单独提交 PR **`T5-PERF-07`**，一并完成：
1. 在 `SDL_Init` 前设置 `SDL_HINT_TIMER_RESOLUTION = "0"`（若应用已显式设置该提示则尊重应用选择）；
2. 在 Windows 的 `lnv_sdl_pump` 存在截止时间时，用 `MsgWaitForMultipleObjectsEx` 同时等待窗口消息与高精度可等待定时器（复用 `src/core/time.c` 同款用法），不再将纳秒截断为毫秒；
3. 验证测试：等待 `2 ms` / `5 ms` / `8 ms` 的误差分布，以及空闲时系统计时器分辨率未被提高。

---

## 5. 零开销保证（未使用时）

1. **默认 `LNV_FRAME_RATE_CAP_NONE`**：主循环不读取额外时钟、不设置额外 `wait_event` 超时、不创建线程或堆分配。
2. **未注册 `LnvPresentCallback`**：热路径仅做一次 `if (w->present_cb != NULL)` 空指针判断，不构造 `LnvPresentInfo`、不查询额外呈现计时扩展、不给 `ON_DEMAND` 增加唤醒。
3. **系统计时器**：`T5-PERF-07` 落地后，Windows 空闲进程不再全局占用 1 ms 系统计时器分辨率（详见 `KI-1112`）。

---

## 6. 已拆出：图形管线缓存持久化

原草案的 `§2.3`、`§4`、`OQ-2`、`OQ-3`（跨进程管线缓存持久化）已从本 RFC **移除**，另行立项前须先完成冷启动测量（清空驱动自身磁盘缓存后，测量各后端首次创建全部内置管线的耗时，只实现数据证明有收益的后端；桌面 D3D12 / Vulkan / Metal 与 Android GLES 驱动多半已有磁盘缓存，最可能有收益的是 Android Vulkan）。

未来重新起草时须修正以下 6 点：
1. **Metal**：`MTLBinaryArchive` 仅支持从 URL 加载 / 向 URL 写出，无法做成“纯内存容器”。
2. **D3D12**：`CreatePipelineLibrary` 要求缓存数据在整个库生命周期内保持有效，必须复制一份，不能仅在创建设备时借用。
3. **移动端生命周期**：Android 不会执行 `lnv_app_destroy`，须在进入后台时按需（仅当有新管线时）保存。
4. **坏缓存防崩环**：损坏缓存可能直接令驱动崩溃而非返回错误；加载前须写标记文件，首帧成功后删除，启动时发现标记仍在则丢弃缓存。
5. **校验算法**：摘要与数据同处一文件，SHA-256 防不了篡改、只防损坏，应复用仓库已有的 `lnvl_crc32c` 避免拖慢启动。
6. **API 形态**：遵循 `docs/api/01-c-api-conventions.md:48` 的 `(void *buf, size_t cap, size_t *out_len)` 约定，不新增自定义缓冲结构体与释放函数。

---

## 7. 验证计划

- **限帧精度（虚拟时钟）**：注入 ±1 ms 随机抖动，分别对 `120 / 60 / 30` 与 `144 / 60` 各运行 `10,000` 帧，断言帧间隔分布与目标吻合且无累积漂移；真机实测给出帧间隔直方图。
- **边界与例外**：非法 `mode` / NaN / Inf / `0` / `1001` 返回 `LNV_ERR_INVALID_ARGUMENT` 且不改原状态；`mode != FIXED` 忽略 `fps`；`lnv_app_poll` 不睡眠；拖动缩放期间不限帧。
- **呈现回调**：注册/清除、回调内销毁窗口遵循 `app->depth` 延迟销毁规则；每帧恰好回调一次且 `frame_number` 递增；`ON_DEMAND` 超时回退 `-1`；Metal 有界队列溢出时仍保证有序且不丢计数；`actual_display_ns == -1` 时不置 `DISPLAY_TIME_VALID`；`_Static_assert` 核对 `LnvPresentInfo` 零填充布局。
- **计时器前置（`T5-PERF-07`）**：Windows 等待 2 / 5 / 8 ms 误差及空闲不提高系统计时器分辨率。

---

## 8. 开放问题结论

- **OQ-1（已定案 = A，Claude，2026-12-22）**：`FIFO` 下非整除目标帧率（如 120 Hz 屏设 90 fps）按 §3.1 预测上屏时间规则吸附到最近 vblank（间隔在 1 与 2 之间交替），不自动修改交换链 `present_mode`，并在头文件说明。
- **OQ-2、OQ-3**：随图形管线缓存持久化移出本 RFC（见 §6）。
