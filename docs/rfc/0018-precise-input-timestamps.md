# RFC-0018: 精确输入时间戳与独立 Raw Input 通道（扩展 RFC-0002）

- 状态：Accepted（2026-12-10，Claude）
- 作者：Neon
- 审查者：Claude
- 关联任务 / ADR / PoC：`T4-RFC-03`、`T4-PLAT-04`、`T4-G2D-01`、`T4-VAL-02`；前置规范 `docs/rfc/0002-platform-api.md`、`docs/adr/0004-platform-sdl3-then-native.md`（决策 7）、`docs/poc/results/poc-8.md`、`docs/multimedia/01-time-and-clocks.md`、`docs/multimedia/04-game2d-and-rhythm.md`、`docs/architecture/08-threading.md`

---

## 动机

`ADR-0004` 决策 7 确立了 Phase 4 精确输入时间戳的架构路线：桌面平台继续复用 `sdl3` 后端，不重写完整 Win32 后端；针对音游（`T4-VAL-02` Lunivect Rhythm，±20 ms Perfect 窗口、目标输入到内容时钟误差 P99 < 2 ms）和低延迟 2D 游戏，在 `Lunivect::Platform` 内以**独立高优先级 Raw Input 线程**采集按键边沿与高精度单调时间戳。

`PoC-8`（`docs/poc/results/poc-8.md`，PR #125 已合并）在 Windows 11 上用 `SendInput` 注入实测证实：
- 主线程平稳 240 Hz 轮询时，主线程 `WM_KEYDOWN` 延迟 P99 已达 **5.208 ms**；
- 当主线程出现 30–50 ms 卡顿时，主线程延迟飙升至 **P99 = 49.020 ms / Max = 50.990 ms**，直接击穿音游判定窗口；
- 独立 `THREAD_PRIORITY_TIME_CRITICAL` Raw Input 线程在同等主线程卡顿下仍保持 **P50 = 0.198 ms / P99 = 1.326 ms、0 丢弃、严格单调**，离线内容时钟判定误差 **P99 = 1.230 ms**。

本 RFC 在 `include/lunivect/platform.h` 上以纯增量方式定义按需开启的精确输入通道（`lnv_platform_raw_input_*`），遵守以下约束：
1. **零模块依赖新增**：`Platform` 仍然只依赖 `Core`；
2. **不破坏 `RFC-0002` ABI**：`LnvPlatformCaps` 与 `LnvEvent` 布局完全不变；
3. **不干扰普通 UI 与 IME 输入**：开启/关闭精确通道不影响 `LNV_EVENT_KEY_DOWN`/`UP`、`LNV_EVENT_TEXT_INPUT`、`LNV_EVENT_TEXT_EDITING`；
4. **解决 Windows `RegisterRawInputDevices` 进程级唯一注册冲突**：明确与 SDL3 原始键盘提示及相对鼠标模式的共存规则；
5. **默认仅前台接收（不用 `RIDEV_INPUTSINK`）**：落实 Claude 在 PR #125 审查中的定案，防止后台窗口误收其他应用的按键。

---

## 范围

| 部分 | 本 RFC | 说明 |
|---|---|---|
| 精确输入能力查询 `LnvPlatformRawInputCaps` | 完整定义 | 带 `size` 字段的独立能力结构，不改动既有 `LnvPlatformCaps` 布局 |
| 精确输入通道生命周期（`enable` / `disable` / `drain` / `stats`） | 完整定义 | 零堆分配无锁 SPSC 消费、硬上限容量与溢出计数上报 |
| Windows 独立 Raw Input 键盘线程契约 | 完整定义 | `THREAD_PRIORITY_TIME_CRITICAL`、`HWND_MESSAGE`、默认无 `RIDEV_INPUTSINK`（前台）、显式 `LNV_RAW_INPUT_BACKGROUND` 选项、QPC→`lnv_time_now_ns()` 单调时钟域、OS 连发去重标记 |
| 与 SDL3 的共存契约 | 完整定义 | 强制关闭 `SDL_HINT_WINDOWS_RAW_KEYBOARD`；验证不影响普通键盘/文本/IME；明确 Phase 4 不含原始鼠标以规避 SDL3 相对鼠标冲突 |
| 非 Windows 平台（Linux / macOS / Android）与 `host` 后端行为 | 完整定义 | 降级路径与 `host` 离线注入接口 `lnv_platform_raw_input_inject` |
| 原始鼠标 / 原始 HID 手柄独立线程 | 不在本 RFC | 留待后续按需扩展；本文说明未来鼠标通道与 SDL3 相对鼠标模式的互斥边界 |

---

## 详细设计

### 一、类型、标志与常量（追加至 `include/lunivect/platform.h`）

```c
/* ==== High-Precision Raw Input Channel (T4-PLAT-04, RFC-0018) ================================ */

typedef uint32_t LnvRawInputDeviceMask;
#define LNV_RAW_INPUT_KEYBOARD 0x1u /* Physical keyboard key make/break edges */

typedef uint32_t LnvRawInputFlags;
#define LNV_RAW_INPUT_BACKGROUND 0x1u /* Opt-in: receive events while unfocused (Win32 RIDEV_INPUTSINK) */

typedef uint32_t LnvRawInputTimestampSource;
#define LNV_RAW_INPUT_TIME_NONE             0u /* Raw input channel unavailable */
#define LNV_RAW_INPUT_TIME_DEDICATED_THREAD 1u /* Independent high-priority OS input thread (Win32 Raw Input QPC) */
#define LNV_RAW_INPUT_TIME_PLATFORM_EVENT   2u /* Fallback: mirrored from platform backend key events */
#define LNV_RAW_INPUT_TIME_HOST_INJECTED    3u /* Host backend: caller-injected timestamps */

#define LNV_RAW_INPUT_DEFAULT_CAPACITY 2048u
#define LNV_RAW_INPUT_MIN_CAPACITY     64u
#define LNV_RAW_INPUT_MAX_CAPACITY     16384u

#define LNV_RAW_INPUT_EVENT_PRESSED    0x1u /* 1 = key down (make), 0 = key up (break) */
#define LNV_RAW_INPUT_EVENT_REPEAT     0x2u /* OS key auto-repeat while key already held */
#define LNV_RAW_INPUT_EVENT_BACKGROUND 0x4u /* Delivered while process was not foreground (RIDEV_INPUTSINK) */

typedef struct LnvPlatformRawInputCaps {
    uint32_t size;                            /* = sizeof(LnvPlatformRawInputCaps) */
    LnvRawInputDeviceMask supported_devices;  /* Devices supported by this backend */
    LnvRawInputTimestampSource time_source;   /* Precision level when enabled */
    bool supports_background;                 /* True if LNV_RAW_INPUT_BACKGROUND is supported */
    uint32_t max_capacity;                    /* Always <= LNV_RAW_INPUT_MAX_CAPACITY */
} LnvPlatformRawInputCaps;

typedef struct LnvRawInputDesc {
    uint32_t size;                            /* = sizeof(LnvRawInputDesc) */
    LnvRawInputDeviceMask devices;            /* Required non-zero bitmask (Phase 4: LNV_RAW_INPUT_KEYBOARD) */
    LnvRawInputFlags flags;                   /* 0 = foreground-only (default); or LNV_RAW_INPUT_BACKGROUND */
    uint32_t capacity;                        /* 0 -> LNV_RAW_INPUT_DEFAULT_CAPACITY (2048); rounded up to pow2 in [64, 16384] */
} LnvRawInputDesc;

typedef struct LnvRawInputEvent {
    int64_t timestamp_ns;                     /* Monotonic non-decreasing in lnv_time_now_ns() domain */
    uint64_t device_id;                       /* Opaque OS device identifier (Win32 HANDLE cast to u64; 0 if unknown) */
    uint32_t scancode;                        /* USB HID usage / LNV_SCANCODE_* matching LnvKeyEventData::scancode */
    LnvRawInputDeviceMask device_kind;        /* LNV_RAW_INPUT_KEYBOARD */
    uint32_t flags;                           /* LNV_RAW_INPUT_EVENT_* */
    uint32_t sequence;                        /* Monotonic per-channel sequence number (wraps at UINT32_MAX) */
} LnvRawInputEvent;

typedef struct LnvRawInputStats {
    uint32_t size;                            /* = sizeof(LnvRawInputStats) */
    uint64_t received_count;                  /* Total events captured by producer since enable */
    uint64_t dropped_count;                   /* Total events dropped on ring overflow since enable */
    uint32_t capacity;                        /* Actual ring capacity (0 when disabled) */
    uint32_t pending;                         /* Approximate unread events currently in ring */
    LnvRawInputTimestampSource time_source;   /* Active timestamp source (NONE when disabled) */
    bool active;                              /* True while enabled */
} LnvRawInputStats;
```

### 二、公共函数签名与线程契约

```c
/**
 * Query high-precision raw input capabilities of `platform`.
 * Caller must set `out_caps->size = sizeof(LnvPlatformRawInputCaps)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @ownership Does not retain `out_caps`.
 * @thread platform-thread
 */
LNV_API LnvResult lnv_platform_raw_input_caps(const LnvPlatform *platform,
                                              LnvPlatformRawInputCaps *out_caps);

/**
 * Enable the high-precision raw input channel on `platform`.
 * Allocates the fixed SPSC ring buffer once and (on Windows) spawns the dedicated input thread.
 * Calling when already enabled returns LNV_ERR_ALREADY_EXISTS (call disable first).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (capacity > 16384),
 *         LNV_ERR_ALREADY_EXISTS, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_PLATFORM.
 * @ownership Does not retain `desc`. Channel is automatically disabled on lnv_platform_destroy.
 * @thread platform-thread
 */
LNV_API LnvResult lnv_platform_raw_input_enable(LnvPlatform *platform,
                                                const LnvRawInputDesc *desc);

/**
 * Disable the raw input channel, unregister OS raw devices, join the dedicated thread (if any),
 * and release the SPSC ring buffer. Idempotent no-op when already disabled or `platform == NULL`.
 * @return None.
 * @ownership Releases channel resources owned by `platform`.
 * @thread platform-thread
 */
LNV_API void lnv_platform_raw_input_disable(LnvPlatform *platform);

/**
 * Drain up to `max_events` pending raw input events into caller-owned `out_events`.
 * Strictly zero heap allocations and wait-free SPSC consumer on the platform thread.
 * When `out_dropped_since_last != NULL`, atomically reads and resets the overflow drop counter
 * accumulated since the previous drain call.
 * Returns LNV_ERR_PRECONDITION if the channel is not currently enabled.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, or LNV_ERR_WRONG_THREAD.
 * @ownership Writes into caller buffer `out_events`.
 * @thread platform-thread
 */
LNV_API LnvResult lnv_platform_raw_input_drain(LnvPlatform *platform,
                                               LnvRawInputEvent *out_events,
                                               uint32_t max_events,
                                               uint32_t *out_count,
                                               uint64_t *out_dropped_since_last);

/**
 * Query cumulative statistics of the raw input channel.
 * Caller must set `out_stats->size = sizeof(LnvRawInputStats)`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @ownership Does not retain `out_stats`.
 * @thread platform-thread
 */
LNV_API LnvResult lnv_platform_raw_input_stats(const LnvPlatform *platform,
                                               LnvRawInputStats *out_stats);

/**
 * Inject synthetic raw input events into the host backend's raw input ring (deterministic testing
 * for Game2D and Rhythm offline latency/judgment verification).
 * On non-host backends, returns LNV_ERR_UNSUPPORTED.
 * If an injected event has `timestamp_ns == 0`, it is filled with `lnv_time_now_ns()`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (not enabled),
 *         LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
 * @ownership Copies `events` into the ring.
 * @thread platform-thread
 */
LNV_API LnvResult lnv_platform_raw_input_inject(LnvPlatform *platform,
                                                const LnvRawInputEvent *events,
                                                uint32_t count);
```

---

### 三、核心行为与平台语义契约

#### 3.1 时钟域与单调性保证

- 所有 `LnvRawInputEvent::timestamp_ns` 均严格位于 **`lnv_time_now_ns()` 的同一单调时钟域**（单位纳秒）：
  - **Windows 独立线程**：在 `WM_INPUT` 到达第一时间调用 `lnv_time_now_ns()`（底层即 `QueryPerformanceCounter` 与 Core 同一 `128-bit` 换算起点），杜绝 `GetMessageTime()` 的 15.6 ms 粗粒度与 49.7 天回绕；
  - **单调钳位**：生产者维护线程私有的 `last_ts_ns`，若 OS 报告或跨核采样出现 `ts < last_ts_ns`，钳位为 `last_ts_ns`，保证输出序列严格单调不减；
  - **与音频内容时钟映射**：消费者在主线程通过 `lnv_audio_position_at(&pos, ev.timestamp_ns)` 直接将输入边沿映射到歌曲内容时钟 `C(t_input)`，完全无须额外跨时钟换算。

#### 3.2 Windows 独立 Raw Input 线程架构（`src/platform/raw_input_win32.c`）

1. **线程与窗口**：
   - `lnv_platform_raw_input_enable` 在 `LnvPlatform` 内创建固定 2 的幂 SPSC 环（容量默认 2048、硬上限 16384），通过 `CreateThread` 启动专用线程并尝试设置 `THREAD_PRIORITY_TIME_CRITICAL`（权限受限时静默保留普通优先级并记一条 `LNV_LOG_WARN`，不失败）；
   - 该线程内部创建私有 `HWND_MESSAGE` 消息窗口，并调用 `RegisterRawInputDevices` 注册键盘设备（`usUsagePage = 0x01, usUsage = 0x06`），`hwndTarget = msg_hwnd`；
   - **线程启动同步**：`enable` 通过事件对象同步等待后台线程完成窗口创建与 `RegisterRawInputDevices` 后再返回；若启动超时或注册失败，主线程必须通过原子退出标记 + 原子读取窗口句柄发送停止消息并**无限期等待**后台线程退出后，方可关闭事件句柄与释放线程状态，严禁提前关闭事件或释放内存（实现返回 `LNV_ERR_IO`，因 `core/base.h` 不设独立 `LNV_ERR_PLATFORM`）。
2. **前景焦点规则与独立线程实测结论（落实 PR #125、PR #134 与 PR #138 审查定案）**：
   - 当 `desc->flags` **未设** `LNV_RAW_INPUT_BACKGROUND`（默认仅前台接收）：
     1. **已验证实现结论（`T4-PLAT-04` PR #138，Windows 11 实测）**：在独立高优先级线程的私有 `HWND_MESSAGE` 上直接以 `dwFlags = 0`（不传 `RIDEV_INPUTSINK`）注册 `(0x01, 0x06)` 键盘设备时，Windows 按**进程级**前台窗口路由原始输入——本进程窗口获焦期间收到 `20/20` 条 `WM_INPUT`（且全部 `GET_RAWINPUT_CODE_WPARAM(wParam) == RIM_INPUT`、`RIM_INPUTSINK == 0`），窗口失焦期间收到 `0/20` 条（对比显式 `RIDEV_INPUTSINK` 在失焦时收到 `20/20` `RIM_INPUTSINK`）。因此默认前台模式直接使用 `dwFlags = 0`，**无需启用下述 `RIDEV_INPUTSINK` 降级方案**；
     2. **保留降级说明**：仅当未来某 Windows 版本破坏上述进程级前景路由时，方可切换至 `RIDEV_INPUTSINK` + 生产者 `GetForegroundWindow()` / `GetWindowThreadProcessId` 前景进程过滤（非本进程直接丢弃且不计入 `dropped_count` / `received_count`）；
   - 当 `desc->flags` **显式设置** `LNV_RAW_INPUT_BACKGROUND`：注册 `RIDEV_INPUTSINK` 且**不做**上述前景进程过滤，在 `GET_RAWINPUT_CODE_WPARAM(wParam) == RIM_INPUTSINK`（或前台窗口不属于本进程）时于事件上置 `LNV_RAW_INPUT_EVENT_BACKGROUND`。
3. **扫描码映射、OS 连发标记与失焦状态清理**：
   - 将 `RAWKEYBOARD` 的 `MakeCode` + `RI_KEY_E0` / `RI_KEY_E1` 映射至与 `LnvKeyEventData::scancode` 完全一致的 USB HID Usage（`LNV_SCANCODE_*`，包含左右 Shift/Ctrl/Alt/Enter/方向键/功能键）；忽略 `MakeCode == 0xFF`（Win32 合成溢出前缀）；
   - 生产者线程维护 512 位（64 字节）按住位图（零分配）：收到 `PRESSED` 时若对应扫描码已在位图中置位，则在该事件上置 `LNV_RAW_INPUT_EVENT_REPEAT`；收到 `UP`（`RI_KEY_BREAK`）时清除位图；
   - **失去焦点时的按键状态契约**：仅前台接收模式下，窗口切走期间松开的键收不到 UP 事件。因此：① 生产者在检测到失焦（平台线程收到 `LNV_EVENT_WINDOW_FOCUS_LOST` 递增原子失焦代次，或生产者前景进程检查发现非本进程）及 `disable` 时必须立即清零 512 位按住位图，防止切回后误标 `REPEAT`；② 上层消费方（特别是 `Game2D` 输入动作映射，将在 `RFC-0020` 中正式引用本条）必须在收到 `LNV_EVENT_WINDOW_FOCUS_LOST` 时将所有活跃动作置为“已释放”，防止切窗卡键。
4. **优雅停机**：
   - `lnv_platform_raw_input_disable` 向 `msg_hwnd` 发送 `WM_QUIT`（或自定义退出消息）并 `WaitForSingleObject` 等待线程退出；后台线程在退出前调用 `RegisterRawInputDevices`（`RIDEV_REMOVE`，`hwndTarget = NULL`）并 `DestroyWindow(msg_hwnd)`，确保零窗口泄漏与零线程悬挂。

#### 3.3 与 SDL3 的共存契约（落实 PR #125 审查约束）

Windows `RegisterRawInputDevices` 在**同一进程内**对每种 `(usUsagePage, usUsage)` 仅允许注册到一个 `HWND`，后注册会静默顶掉先注册：
1. **键盘共存**：
   - `src/platform/backend_sdl3.c` 在初始化 SDL3 前显式设置 `SDL_SetHint(SDL_HINT_WINDOWS_RAW_KEYBOARD, "0")`，确保 SDL3 永不注册 `(0x01, 0x06)` 原始键盘设备，从而避免与本通道互相顶替；
   - 本通道不设 `RIDEV_NOLEGACY`，因此 Windows 照常向 SDL3 窗口派发 `WM_KEYDOWN`/`WM_KEYUP`/`WM_CHAR` 与 TSF/IME 组合消息；
   - 一致性测试必须验证：在开启、运行、关闭 `LNV_RAW_INPUT_KEYBOARD` 全过程，SDL3 的普通 `LNV_EVENT_KEY_DOWN`/`UP`、`LNV_EVENT_TEXT_INPUT` 与 `LNV_EVENT_TEXT_EDITING` 均不受影响。
2. **鼠标未来共存边界**：
   - SDL3 在相对鼠标模式下会注册 `(0x01, 0x02)` 原始鼠标设备；因此本 RFC **不纳入原始鼠标**，避免与 SDL3 相对鼠标模式冲突；
   - 若未来 RFC 扩展 `LNV_RAW_INPUT_MOUSE`，必须规定与 SDL3 相对鼠标模式互斥或由单一协调器托管注册。

#### 3.4 无锁 SPSC 缓冲与溢出策略

- 环形缓冲为单生产者（Raw Input 线程）单消费者（平台线程）无锁 SPSC，读写下标使用 `LnvAtomicU32`（`ACQUIRE`/`RELEASE` 配对，满足 `08-threading.md` 与 TSan）；
- 生产者路径严格零堆分配、零互斥锁、零日志格式化、零系统文件 IO；
- **溢出策略：丢弃最新（Drop-Newest）**：当 `(write_idx - read_idx) >= capacity` 时，生产者绝不修改消费者独占的 `read_idx`，直接丢弃新事件并原子递增 `dropped_total` 与 `dropped_since_last`（同时仍递增 `sequence`，便于消费端观测空洞）。默认 2048 槽即便在 1000 Hz 键盘满载连击下也可缓冲超过 1 秒的极端卡顿，且在 `drain` 时如实上报 `out_dropped_since_last`；
- 线程记入 `docs/architecture/08-threading.md §1` 线程总表（在 `T4-PLAT-04` 实施时同步更新）。

#### 3.5 非 Windows 平台与 `host` 后端降级语义

| 平台 / 后端 | `caps.supported_devices` | `caps.time_source` | `enable(KEYBOARD)` 行为 | 说明 |
|---|---|---|---|---|
| Windows (`sdl3`) | `LNV_RAW_INPUT_KEYBOARD` | `DEDICATED_THREAD` | 启动独立 Raw Input 线程（`QPC`） | 完整高精度实现；`supports_background = true` |
| Linux / macOS / Android (`sdl3`) | `LNV_RAW_INPUT_KEYBOARD` | `PLATFORM_EVENT` | 在 `poll_event`/`wait_event` 收到键盘事件时镜像写入同一 SPSC 环（采用 SDL3 转换到 `lnv_time_now_ns()` 的事件时间戳） | 降级路径；`supports_background = false`（传 `BACKGROUND` 返回 `LNV_ERR_UNSUPPORTED`）；未来可无缝升级为 Linux `evdev` / macOS `IOHIDManager` 独立线程而不改上层代码 |
| `host` 后端 | `LNV_RAW_INPUT_KEYBOARD` | `HOST_INJECTED` | 分配 SPSC 环，接受 `lnv_platform_raw_input_inject` 写入与 `drain` 读出 | 全平台 CI 确定性测试与 Game2D/Rhythm 离线判定回归统一入口 |

---

## 兼容性

- **纯增量扩展 `include/lunivect/platform.h`**：不改动 `LnvPlatformCaps`、`LnvEvent` 或任何既有函数签名，100% 源码与 ABI 向后兼容；
- **模块依赖边不变**：`Platform -> Core`，不新增依赖边；
- **关闭 Platform 零影响**：受现有 `LNV_ENABLE_PLATFORM` 门控。

---

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 直接覆盖 `LnvEvent::timestamp_ns`（在 SDL3 事件里回填 Raw Input 时间戳） | 主线程卡顿时 SDL3 `WM_KEYDOWN` 仍滞后 30–50 ms，且 `WM_INPUT` 与 `WM_KEYDOWN` 在重复键、IME 吞键与丢包场景下 1:1 匹配极其脆弱；独立通道与 UI/IME 彻底解耦且零匹配歧义 |
| 溢出时覆盖最旧事件（Drop-Oldest） | 无锁 SPSC 下生产者不能安全推进消费者独占的 `read_idx`，改用互斥锁会破坏高优先级输入线程的无锁确定性 |
| 直接修改 `LnvPlatformCaps` 末尾追加字段 | `LnvPlatformCaps` 无 `size` 字段，增字段会破坏既有调用方 ABI；独立带 `size` 的 `LnvPlatformRawInputCaps` 保持 100% 向后兼容 |

---

## 测试计划（供 `T4-PLAT-04` 实施）

1. **Windows 独立 Raw Input 线程与主线程卡顿对照**：启动窗口 + `enable(KEYBOARD)`，主线程人为卡顿 40 ms 期间后台线程用 `SendInput` 注入 100 次键边沿，断言 `drain` 收到全部边沿、时间戳严格单调、延迟不受主线程 40 ms 卡顿拖累，且 `LNV_RAW_INPUT_EVENT_REPEAT` 正确标注连发；
2. **前台焦点默认行为（无 `RIDEV_INPUTSINK`）**：验证默认 `flags = 0` 下仅在应用前景时接收；验证显式 `LNV_RAW_INPUT_BACKGROUND` 开启与关闭无泄漏；
3. **SDL3 共存一致性测试**：开启/运行/关闭 `LNV_RAW_INPUT_KEYBOARD` 期间，注入/验证常规 `LNV_EVENT_KEY_DOWN`/`UP`、`LNV_EVENT_TEXT_INPUT` 与 `LNV_EVENT_TEXT_EDITING`（IME 组合）均正常投递，无事件丢失或冲突；
4. **`host` 后端注入、溢出与零分配测试**：向容量 64 的环连续注入 100 条事件，断言前 64 条完整保留、后 36 条按 drop-newest 丢弃、`out_dropped_since_last == 36` 且第二次 `drain` 归零；预热后 `drain` 10 000 次断言 `LnvTrackingAllocator` 增量为 0；
5. **非 Windows 降级与非法参数/重复开关压力**：100 次 `enable`/`disable` 反复启停零泄漏、零线程残留（ASan/TSan 通过）；非法容量（`> 16384`）、未知设备位/标志位、未开启调 `drain`、重复 `enable` 全部返回预期错误码；
6. **真机硬件实测（`manual`）**：1000 Hz 硬件键盘抖动实测继续标为 `manual`，留待负责人。

---

## 审定决议（2026-12-10，Claude）

1. **OQ-1（非 Windows 平台降级策略）**：采纳 **方案 A**。Linux / macOS / Android 开启 `LNV_RAW_INPUT_KEYBOARD` 时进入 `LNV_RAW_INPUT_TIME_PLATFORM_EVENT` 降级模式并如实上报精度等级，使上层游戏与音游代码保持单一消费路径。
2. **OQ-2（`lnv_platform_raw_input_inject` 适用后端）**：仅允许在 `LNV_PLATFORM_BACKEND_HOST` 上调用，`sdl3` 后端返回 `LNV_ERR_UNSUPPORTED`。
3. **OQ-3（Phase 4 设备位范围）**：Phase 4 仅定义 `LNV_RAW_INPUT_KEYBOARD = 0x1u`，不预留空转的 `GAMEPAD` 位。
4. **独立线程前台过滤降级与失焦状态契约**：`T4-PLAT-04` 首步实测 `dwFlags = 0` 在独立线程 `HWND_MESSAGE` 上能否接收输入；若收不到则默认改为注册 `RIDEV_INPUTSINK` 并在生产者按 `GetForegroundWindow()` 所属进程过滤（非本进程直接丢弃且不计入 `dropped_count`），显式 `LNV_RAW_INPUT_BACKGROUND` 跳过过滤；失焦时生产者清零按住位图、Game2D 在收到 `LNV_EVENT_WINDOW_FOCUS_LOST` 时释放所有动作（供 `RFC-0020` 引用）。
