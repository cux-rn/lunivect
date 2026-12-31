# RFC-0025：移动端平台层（Android / iOS）、多点触控手势与非 Windows 无障碍 API

- **状态**：Accepted（2026-12-20，Claude，PR #324；OQ-1 至 OQ-4 审定记录见 §12）
- **任务编号**：`T7-RFC-01`（驱动 `T7-TOUCH-01`、`T7-AND-01`、`T7-IOS-01`、`T7-A11Y-01`、`T7-COMPAT-01`）
- **起草**：Neon（2026-12-20）
- **关联文档**：`docs/tasks/phase5-7-taskbook.md`（§2 第 8 项、§4.3）、`docs/architecture/04-modules.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`、`docs/architecture/10-platform.md`、`docs/architecture/11-cross-platform.md`、`docs/architecture/14-dependencies.md`、`docs/rfc/0002-platform-abstraction.md`、`docs/rfc/0008-text.md`、`docs/rfc/0011-ui.md`、`docs/rfc/0017-a11y-uia-and-semantics.md`、`docs/rfc/0021-host-interface-evolution-and-abi.md`、`docs/rfc/0023-phase5-pro-widgets-and-uia-richtext.md`、`docs/rfc/0026-desktop-integration-and-inspect.md`、`docs/adr/0020-gles3-and-gl33-backend.md`、`DECISIONS.md`（2026-12-05、2026-12-14、2026-12-20）
- **API 稳定度与模块边界**：本 RFC 新增的全部公共符号在 1.0 期间标注 `@stability experimental`（按 `RFC-0021` §3 增量扩展既有头文件，不新增错误码、不增大 `sizeof(LnvEvent)`、不破坏 `specs/abi-1.0.json` 与 `tests/abi/test_abi_layout.c` 既有基线）。不新增 `tools/checks/modules.json` 依赖边（`Audio` 不依赖 `Platform`，`UI` 不依赖 `Platform`，`App` 不强制依赖 `Audio`）。

---

## 1. 背景与目标

Lunivect 1.0 明确包含完整的 Android 适配、iOS 适配（Tier 2，CI 以 `ios-arm64` 交叉编译 + iOS Simulator 验收）、多点触控手势与触控惯性滚动，以及 macOS `NSAccessibility` / iOS `VoiceOver` / Android `TalkBack` 三个非 Windows 原生无障碍桥接（`DECISIONS.md` 2026-12-14、2026-12-20）。

本 RFC 固定以下范围的架构决策、公共 C17/C++17 API 契约、线程与生命周期不变量及可机检门禁：

1. **Android 平台后端**：AGDK `GameActivity` + `GameTextInput` 源码编译（NDK r30 + `c++_static`，最低 API 26）、独立原生主线程与防死锁契约、16 KB ELF 页对齐门禁（覆盖 `arm64-v8a` 与 `x86_64`，1.0 不支持 `armeabi-v7a`）、Prefab AAR 打包；
2. **iOS 平台后端**：`UIKit` + `CAMetalLayer` + `UITextInput` + `AVAudioSession`、`lnv_ios_main`（主线程即 owner 线程）、120 Hz ProMotion（含 `CADisableMinimumFrameDurationOnPhone`）、`PrivacyInfo.xcprivacy`、`XCFramework` + SwiftPM；
3. **跨移动平台统一契约**：线程与主循环、表面销毁 ≠ 设备丢失、Pause ≠ Background、单原生窗口与覆盖层及 `DockSpace` 跨平台布局往返保留、安全区/手势条/软键盘 insets 与自动避让、软键盘文本镜像同步协议、触摸选词与浮动工具栏、触摸拖拽归属与嵌套滚动、返回手势（含预测性返回与归属锁定）、SAF / 安全作用域描述符文件访问（含显示名与持久化令牌）、音频焦点与路由变更、系统字体缩放、既有 `platform.h` 移动端行为表与能力位、外接键鼠/触控笔复用既有事件；
4. **多点触控手势与惯性滚动**（`T7-TOUCH-01`）：UI 层手势识别器（`LNV_UI_EVENT_PINCH` / `ROTATE` / `SWIPE`）、48 dp 触控热区精确命中规则与 `ScrollView`/`ListView` 触摸拖拽滑行；
5. **Android 系统字体与 SA 断行**：`AFontMatcher`（API 29+）+ `/system/etc/fonts.xml`（API 26–28）与 NDK ICU4C 断行（API 31+）；
6. **非 Windows 无障碍桥接**（`T7-A11Y-01`）：TalkBack（不可变语义快照）、VoiceOver 与 macOS `NSAccessibility` 共用既有语义树（Linux `AT-SPI2` 延后 1.1）。

### 1.1 已锁定的前置架构决策（无需再议）

1. **Android 宿主与构建**：采用 AGDK `GameActivity` 与 `GameTextInput` **源码**（Apache-2.0），以 **NDK r30 + `c++_static`** 编译（2026-12-05 已定），最低 **API 26**。
2. **表面销毁 ≠ 设备丢失**：`SURFACE_DESTROYED` 只释放交换链，GPU 设备与全部资源保留；回前台重建交换链。
3. **移动端单原生窗口**：弹出层、对话框、停靠面板都在同一表面内覆盖显示；创建第二个窗口返回 `LNV_ERR_UNSUPPORTED`；`DockSpace` 在移动端不浮出次级原生窗口。
4. **全面屏与软键盘 insets**：目标 API 35 起系统强制内容铺满屏幕，安全区、刘海、系统手势条与软键盘高度均通过 insets 上报；获得焦点的可编辑控件按其上报的光标矩形自动滚到软键盘上方。
5. **返回手势**：`LNV_EVENT_BACK_REQUESTED`，支持预测性返回；存在弹出层/覆盖层时由 UI 独占并关闭最上层覆盖层，无覆盖层时交给应用。
6. **系统文件选择（SAF / 安全作用域 URL）**：打开和保存走系统文件选择器，返回不透明 URI 而非路径；提供基于描述符的读写、显示名查询与持久化权限令牌接口，禁止假装有 POSIX 文件路径。
7. **触控目标与默认密度**：触控目标最小 **48 dp**，移动端默认 `LNV_DENSITY_COMFORTABLE` 密度；桌面默认外观与密度不变。
8. **高刷新率不空转**：Android 用 `AChoreographer`（iOS 用 `CADisplayLink`）对齐系统刷新率（60 / 90 / 120 Hz），静止时不空转。
9. **无障碍共用语义树**：TalkBack、VoiceOver、macOS `NSAccessibility` 统一消费既有 `LnvUi` 语义树与增量事件队列。
10. **16 KB 页对齐门禁**：库与示例 APK/AAR 的全部原生 ELF 段（`arm64-v8a` 与 `x86_64`）按 16 KB 对齐，设为 CI 可检查门禁。

---

## 2. 平台后端标识、事件枚举与核心数据结构

所有新增枚举与常量采用追加式数值，与 `include/lunivect/core/event.h` 既有常量及已接受的 `RFC-0026` 常量（`0x103u` `SYSTEM_PREFS_CHANGED`、`0x104u` `LOCALE_CHANGED`、`0x505u` `DRAG_OUT_COMPLETE`、`0x603u` `TRAY_ACTIVATED`、`0x604u` `APP_MENU_ACTIVATED`）**严格无冲突**。

### 2.1 `include/lunivect/platform.h` 后端常量与 `LnvPlatformCapsEx` 能力位扩展

```c
/* 平台后端枚举追加（接 0..2） */
#define LNV_PLATFORM_BACKEND_ANDROID 3u /* AGDK GameActivity + GameTextInput (Android) */
#define LNV_PLATFORM_BACKEND_IOS     4u /* UIKit + CAMetalLayer (iOS) */
```

- `LNV_PLATFORM_BACKEND_AUTO`（`0u`）在 Android 构建中选 `LNV_PLATFORM_BACKEND_ANDROID`，在 iOS 构建中选 `LNV_PLATFORM_BACKEND_IOS`，在桌面仍优先 SDL3（无 SDL3 时回退 `HOST`）。
- 在非对应平台上显式请求 `ANDROID` 或 `IOS` 后端返回 `LNV_ERR_UNSUPPORTED`。

在 `LnvPlatformCapsEx`（`include/lunivect/platform.h`，首字段为 `uint32_t size`）末尾按 `RFC-0021` 规则追加 5 个能力位（`lnv_platform_caps_ex_default()` 全置 `false`，`lnv_platform_caps_ex` 仅写入 `out_caps->size` 覆盖范围内字段），应用须按能力位而非后端枚举分支：

```c
/* Tail additions to LnvPlatformCapsEx (after system_locale; @stability experimental): */
    bool multi_window;    /* desktop SDL3: true; Android / iOS: false (single native window) */
    bool window_insets;   /* Android / iOS: true (safe-area / cutout / gesture / IME insets) */
    bool haptics;         /* true when trigger_haptic is supported on this platform/device */
    bool orientation;     /* true when set_preferred_orientation is supported */
    bool back_intercept;  /* Android: true (system back & predictive back); desktop / iOS: false */
```

### 2.2 `include/lunivect/core/event.h` 新增事件与载荷（零 ABI 尺寸变动）

不修改既有 `LnvEvent` 固定头部字段（`type`、`window_id`、`timestamp_ns`），所有新载荷尺寸均 `<= 56` 字节、对齐 `<= 8`（`LnvPointerEventData` 在 64 位下为 56 字节、对齐 8），**`sizeof(LnvEvent)` 保持 72 字节、`alignof(LnvEvent)` 保持 8 字节完全不变**（由 `tests/abi/test_abi_layout.c` 锁定）。

```c
/* App lifecycle & system navigation (0x105..0x10A; 0x103..0x104 reserved by RFC-0026) */
#define LNV_EVENT_WILL_ENTER_BACKGROUND 0x105u /* app about to become invisible: drain GPU, save state */
#define LNV_EVENT_DID_ENTER_BACKGROUND  0x106u /* app is no longer visible */
#define LNV_EVENT_WILL_ENTER_FOREGROUND 0x107u /* app is about to become visible */
#define LNV_EVENT_DID_ENTER_FOREGROUND  0x108u /* app is active in foreground again */
#define LNV_EVENT_LOW_MEMORY            0x109u /* OS memory pressure; u.low_memory */
#define LNV_EVENT_BACK_REQUESTED        0x10Au /* system back / predictive back; u.back */

/* Surface & insets (0x210..0x212) */
#define LNV_EVENT_SURFACE_CREATED       0x210u /* native render surface ready/recreated */
#define LNV_EVENT_SURFACE_DESTROYED     0x211u /* native render surface detached (device kept) */
#define LNV_EVENT_INSETS_CHANGED        0x212u /* safe area / cutout / gesture bar / IME insets changed */

/* Soft-keyboard mirror-based edit (0x304; §5.2) */
#define LNV_EVENT_TEXT_REPLACE          0x304u /* replace mirror range [a, b) with text/sel/comp; u.text_replace */

/* OS-supplied precision trackpad gestures ONLY (0x410..0x412; §8.3, NOT emitted by touch backends) */
#define LNV_EVENT_GESTURE_PINCH         0x410u /* OS trackpad pinch; u.gesture */
#define LNV_EVENT_GESTURE_ROTATE        0x411u /* OS trackpad rotate; u.gesture */
#define LNV_EVENT_GESTURE_SWIPE         0x412u /* OS trackpad swipe; u.gesture */

/* Audio session interruption & route changes (0x60A..0x60B; window_id == 0). First planned as 0x605..0x606, which
 * LNV_EVENT_MEDIA_CONTROL (RFC-0031) and LNV_EVENT_OPEN_FILES have taken since (changed 2026-12-30, T7-IOS-01). */
#define LNV_EVENT_AUDIO_INTERRUPTION    0x60Au /* OS audio focus/interruption; u.audio_interruption */
#define LNV_EVENT_AUDIO_ROUTE_CHANGED   0x60Bu /* headphone unplug / route switch; u.audio_route */
```

在既有 `LnvFileDialogEventData`（`include/lunivect/core/event.h`）末尾利用既有 4 字节尾部填充（64 位下位于 `LnvResult result` 后的偏移 `28..31`）新增 `uint32_t flags` 字段，**`sizeof(LnvFileDialogEventData)` 保持精确 32 字节、`alignof == 8` 完全不变**：

```c
#define LNV_FILE_DIALOG_FLAG_OPAQUE_URI 0x1u /* paths[] are opaque OS URIs (SAF/bookmark); use lnv_platform_file_* */

typedef struct LnvFileDialogEventData {
    uint64_t request_id;          /* offset 0 */
    const char *const *paths;     /* offset 8 */
    uint32_t path_count;          /* offset 16 */
    int32_t filter;               /* offset 20 */
    LnvResult result;             /* offset 24 */
    uint32_t flags;               /* offset 28 (occupies existing 4-byte tail padding); LNV_FILE_DIALOG_FLAG_* */
} LnvFileDialogEventData;         /* 64-bit: sizeof == 32, alignof == 8 (unchanged) */
```

新增事件载荷结构（归入 `LnvEvent::u`，均为无堆分配值类型）：

```c
typedef uint32_t LnvMemoryPressureLevel;
#define LNV_MEM_PRESSURE_MODERATE 0u
#define LNV_MEM_PRESSURE_HIGH     1u
#define LNV_MEM_PRESSURE_CRITICAL 2u

typedef struct LnvLowMemoryEventData {
    LnvMemoryPressureLevel level;
} LnvLowMemoryEventData; /* 4 B, align 4 */

typedef uint32_t LnvBackPhase;
#define LNV_BACK_COMMIT              0u /* final back action */
#define LNV_BACK_PREDICTIVE_START    1u /* Android 14+ predictive gesture began */
#define LNV_BACK_PREDICTIVE_PROGRESS 2u /* progress in [0, 1] */
#define LNV_BACK_PREDICTIVE_CANCEL   3u /* user aborted back gesture */

typedef uint32_t LnvBackEdge;
#define LNV_BACK_EDGE_NONE  0u
#define LNV_BACK_EDGE_LEFT  1u
#define LNV_BACK_EDGE_RIGHT 2u

typedef struct LnvBackEventData {
    LnvBackPhase phase;
    LnvBackEdge  edge;
    float        progress; /* [0.0, 1.0] for PREDICTIVE_PROGRESS, else 0.0 */
    float        touch_x;  /* DIP in window coords, or 0 if hardware key */
    float        touch_y;  /* DIP in window coords, or 0 if hardware key */
} LnvBackEventData; /* 20 B, align 4 */

/* Platform -> UI mirror edit payload (LNV_EVENT_TEXT_REPLACE); all offsets are UTF-8 bytes (§5.2) */
typedef struct LnvTextReplaceEventData {
    const char *text;           /* replacement UTF-8, NUL-terminated; valid until next poll/wait */
    uint64_t    revision;       /* echoes LnvTextInputConfig::revision this edit is based on */
    uint32_t    replace_start;  /* mirror UTF-8 byte start [replace_start, replace_end) */
    uint32_t    replace_end;    /* mirror UTF-8 byte end */
    uint32_t    selection_start;/* new selection start in post-edit mirror (UTF-8 bytes) */
    uint32_t    selection_end;  /* new selection end in post-edit mirror (UTF-8 bytes) */
    int32_t     composing_start;/* new composition start in post-edit mirror (-1 = none) */
    int32_t     composing_end;  /* new composition end in post-edit mirror (-1 = none) */
} LnvTextReplaceEventData; /* 40 B, align 8 */

typedef uint32_t LnvGesturePhase;
#define LNV_GESTURE_BEGIN  0u
#define LNV_GESTURE_UPDATE 1u
#define LNV_GESTURE_END    2u
#define LNV_GESTURE_CANCEL 3u

typedef uint32_t LnvSwipeDirection;
#define LNV_SWIPE_NONE  0u
#define LNV_SWIPE_LEFT  1u
#define LNV_SWIPE_RIGHT 2u
#define LNV_SWIPE_UP    3u
#define LNV_SWIPE_DOWN  4u

typedef struct LnvGestureEventData {
    LnvGesturePhase   phase;
    uint32_t          finger_count; /* active fingers/contacts */
    float             center_x;     /* centroid X in window DIP */
    float             center_y;     /* centroid Y in window DIP */
    float             scale;        /* pinch: multiplicative delta since previous UPDATE (1.0 at BEGIN) */
    float             rotation_rad; /* rotate: angular delta in radians, CCW positive (0.0 at BEGIN) */
    float             velocity_x;   /* DIP/s at END */
    float             velocity_y;   /* DIP/s at END */
    LnvSwipeDirection direction;    /* for SWIPE, else LNV_SWIPE_NONE */
} LnvGestureEventData; /* 36 B, align 4 */

typedef uint32_t LnvAudioInterruptionPhase;
#define LNV_AUDIO_INTERRUPTION_BEGAN 0u
#define LNV_AUDIO_INTERRUPTION_ENDED 1u

typedef struct LnvAudioInterruptionEventData {
    LnvAudioInterruptionPhase phase;
    uint32_t                  reason;        /* 0 = unspecified; 1 = transient/focus loss; 2 = permanent loss */
    bool                      should_resume; /* valid when phase == ENDED */
} LnvAudioInterruptionEventData; /* 12 B, align 4 */

typedef uint32_t LnvAudioRouteChangeReason;
#define LNV_AUDIO_ROUTE_OTHER                  0u
#define LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE 1u /* headphones / Bluetooth disconnected (becoming noisy) */
#define LNV_AUDIO_ROUTE_NEW_DEVICE_AVAILABLE   2u /* headphones / external output connected */

typedef struct LnvAudioRouteEventData {
    LnvAudioRouteChangeReason reason;
} LnvAudioRouteEventData; /* 4 B, align 4 */
```

在 `LnvEvent::u` 中追加 6 个成员：`low_memory`、`back`、`text_replace`、`gesture`、`audio_interruption`、`audio_route`。

---

## 3. 线程模型、主循环、生命周期与表面分离契约

### 3.1 移动端线程与主循环模型（强制架构决策）

#### 3.1.1 Android：Java 主线程与独立 Lunivect 原生线程分离

- **双线程结构**：Android 的 Java 主线程（UI Looper 线程）负责 `GameActivity` 系统回调、`InputConnection`、Insets、`OnBackInvokedCallback`、`AccessibilityNodeProvider` 等 OS 交互；Lunivect 应用运行在**独立的原生线程**（Lunivect 线程）上，该线程是 `LnvContext` / `LnvPlatform` / `LnvGpuDevice` / `LnvUi` / `LnvApp` 的唯一 owner 线程，可在其中正常阻塞调用 `lnv_app_run`。
- **入口函数签名与 `GameActivity_onCreate` 导出方（`include/lunivect/platform_android.h`）**：
  ```c
  /**
   * Application entry point implemented by standalone Android apps; invoked on the native
   * Lunivect thread (which becomes the owner thread for LnvContext / LnvPlatform / LnvApp).
   *
   * Activity recreation rule: if Android destroys and recreates the Activity within the same
   * OS process, `GameActivity_onCreate` spawns a fresh Lunivect thread and invokes
   * `lnv_android_main` again. Applications MUST clean up all resources before returning on
   * `LNV_EVENT_TERMINATING` and MUST NOT rely on dirty static/global state across calls.
   *
   * @thread native-lunivect-thread
   * @ownership Borrows `game_activity` and `saved_state` (NULL if none) for the Activity lifetime.
   * @stability experimental
   */
  void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size);
  ```
  - **谁导出 `GameActivity_onCreate`**：默认由静态库 `Lunivect::AndroidEntry`（`lunivect_android_entry`，含 `src/platform/backend_android_entry.c` 与锁定版 `lnv_agdk`；CMake 开关 `LNV_ANDROID_DEFAULT_ENTRY` 默认 `ON`）导出 `GameActivity_onCreate`：安装 AGDK 回调、启动 Lunivect 原生线程、自动完成线程局部 `GameActivity*` 绑定并调用用户实现的 `lnv_android_main`。需要自定义 `GameActivity_onCreate` 的嵌入式宿主可关闭 `LNV_ANDROID_DEFAULT_ENTRY=OFF`（此时 `lunivect_android_entry` 仍会构建并提供 `lnv_android_entry_default_agdk_ops()` 与 AGDK，仅不导出 `GameActivity_onCreate`），在自有原生线程中显式调用 `lnv_platform_android_attach_activity_ex(game_activity, lnv_android_entry_default_agdk_ops())`（或传入自定义并经校验的 `LnvAndroidAgdkOps`）。旧签名 `lnv_platform_android_attach_activity(game_activity)` 等价于 `ops == NULL`：若桥接尚未通过 `lnv_platform_android_entry_start` 获得回调表，软键盘、window insets 与 IME 镜像同步均不可用，相关调用返回 `LNV_ERR_UNSUPPORTED`。
  - **同进程 Activity 重建**：当 `onDestroy` 触发时，Java 主线程投递 `LNV_EVENT_TERMINATING` 并等待旧 Lunivect 线程退出完毕；若系统在同一进程内再次创建 Activity，`GameActivity_onCreate` 启动新的 Lunivect 线程并再次调用 `lnv_android_main`。
- **两条强制同步回调（Java 主线程必须等待 Lunivect 线程处理完毕再返回）**：
  1. **表面销毁（`onNativeWindowDestroyed`）**：`include/lunivect/gpu.h` 要求 `LnvGpuSwapchain` 存活期间底层原生表面（`ANativeWindow*`）必须持续有效。Java 主线程必须入队 `LNV_EVENT_SURFACE_DESTROYED`、唤醒 Lunivect 线程，并**阻塞等待 Lunivect 线程完成 `lnv_gpu_wait_idle` + `lnv_gpu_swapchain_destroy` 后发回完成信号，方可返回**（禁止超时跳过，避免在活交换链下销毁 `ANativeWindow` 引发驱动崩溃）。
  2. **进入后台（`onStop`）**：Java 主线程入队 `LNV_EVENT_WILL_ENTER_BACKGROUND` → `LNV_EVENT_DID_ENTER_BACKGROUND`、唤醒 Lunivect 线程，并**阻塞等待 Lunivect 线程完成后台保存与 GPU 排空（`lnv_gpu_wait_idle`），最长等待 2,000 ms（2 秒）**；超时后记录一条 `LNV_LOG_WARN` 日志（含当前阶段与帧号）并放行 Java 主线程返回，避免触发 Android ANR。
- **死锁预防铁律（正式规则）**：
  - **规则（Mandatory）**：**Lunivect 线程绝不允许同步等待 Java 主线程**（禁止阻塞式 `runOnUiThread` + 等待信号、禁止在 Lunivect 线程获取可能被 Java 主线程持跨同步等待的锁、禁止任何需要 Java Looper 同步响应的 JNI 调用）。
  - 所有从 Lunivect 线程发起的 Java 主线程操作（`set_text_input_ex`、`show_file_dialog`、`set_preferred_orientation`、`trigger_haptic`、`set_back_intercept`、`open_url`、`moveTaskToBack` 等）一律通过 `Handler.post` **异步投递（fire-and-forget）**，如需返回结果则经 `LnvPlatform` 事件队列 + `lnv_platform_wake` 异步回传。
  - 测试计划（§13）强制包含并发压力与防死锁验证测试 `android.threading_no_deadlock`（含模拟慢保存 > 2 s 验证 2 秒超时放行与日志）。

#### 3.1.2 iOS：主线程即 owner 线程，由 `CADisplayLink` 与 RunLoop 驱动 `lnv_app_poll`

- iOS 的 UIKit 主线程**就是** Lunivect 的 owner 线程，且 `UIApplicationMain` 永不返回。
- 在 `include/lunivect/platform_ios.h` 提供标准入口函数 `lnv_ios_main`：
  ```c
  typedef LnvResult (*LnvIosInitFn)(void *user, LnvApp **out_app);
  typedef void (*LnvIosShutdownFn)(void *user, LnvApp *app);

  /**
   * Enter UIKit (`UIApplicationMain`), invoke `init_fn` on the main thread inside
   * `application:didFinishLaunchingWithOptions:`, and drive `lnv_app_poll` from `CADisplayLink`
   * and CFRunLoop event sources without ever blocking the main RunLoop. Invokes `shutdown_fn`
   * (if non-NULL) before termination.
   * @thread main-thread (becomes the owner thread for LnvContext / LnvPlatform / LnvApp)
   * @ownership `init_fn` creates `*out_app`; `shutdown_fn` (or default cleanup) destroys it.
   * @return Does not return on iOS once UIApplicationMain starts; returns LNV_ERR_INVALID_ARGUMENT
   *         if `init_fn == NULL`, or LNV_ERR_UNSUPPORTED on non-iOS platforms.
   * @stability experimental
   */
  LNV_API LnvResult lnv_ios_main(int argc, char **argv,
                                 LnvIosInitFn init_fn, LnvIosShutdownFn shutdown_fn, void *user);
  ```
- **`lnv_app_run` 在 iOS 上的行为**：在 iOS 平台上调用 `lnv_app_run(app)` **直接返回 `LNV_ERR_UNSUPPORTED`**，并通过 `lnv_context_last_error` 说明原因（UIKit 拥有主 RunLoop，在主线程阻塞循环会饿死 UIKit 事件并触发 iOS Watchdog 强杀 `0x8badf00d`；请改用 `lnv_ios_main` 或由 `CADisplayLink` / RunLoop 驱动非阻塞 `lnv_app_poll`）。
- **2026-12-30 修订（`T7-IOS-01` 第一段写代码时定的）**：
  1. **`init_fn` 在程序第一次到前台时才调用**，不在 `didFinishLaunching` 里：系统可以把程序直接在后台启动（例如预热），那时提交 GPU 命令会被杀掉。`*out_app` 之前没有任何 Lunivect 对象，所以应用察觉不到差别。
  2. `Info.plist` 里有 `UIApplicationSceneManifest` 时用场景（`UIScene`），没有时用旧的应用级回调；两条路调用同一套函数。模板和 `examples/device-test` 都带场景，因为新的系统要求它。
  3. 一次启动只有一个视图和一个 `CAMetalLayer`，它们活到进程结束。窗口创建时发 `SURFACE_CREATED` → `WINDOW_RESIZED` → `INSETS_CHANGED`；iOS 上**不会**有 `SURFACE_DESTROYED`，§3.3 的无表面期只在 Android 上出现。
  4. `lnv_app_quit` 或最后一个窗口关掉以后调用 `shutdown_fn`，然后 `exit(0)`；`init_fn` 失败时写一条日志，然后 `exit(1)`。
  5. 在后台不画、不碰显卡；只有应用用 `lnv_app_set_timer` 设的定时器照常叫（§8.5.2，系统还让程序跑着的时候），`lnv_ui_post` 投递的任务等到回前台再跑。
  6. **帧节拍**：没有事做 100 毫秒以后停掉 `CADisplayLink`，下一个到期的定时器交给 `CFRunLoopTimer`，`lnv_platform_wake` 走 `CFRunLoopSource`。20 毫秒以内就到期的不停，免得来回开关。
  7. 和 Android 共用的部分（事件次序、安全区合并、手指编号、触摸点排队）在 `src/platform/mobile_window.c`，纯 C，桌面上测（`mobile.*`、`app.ios.*`）。因此 Android 也有两处跟着变：应用已经有焦点时新建的窗口马上收到 `WINDOW_FOCUS_GAINED`；`display_info` 的 `usable_bounds` 照 §9 扣掉安全区。

#### 3.1.3 TalkBack 无障碍线程桥接（不可变语义快照）

- Android 的 `AccessibilityNodeProvider`（`createAccessibilityNodeInfo`、`performAction`、`findFocus`、`findAccessibilityNodeInfosByText`）在 **Java 主线程同步调用**，严禁跨线程直接读取 `LnvUi` 内部树，也严禁按 §3.1.1 死锁预防规则同步阻塞等 Lunivect 线程。
- **按需不可变快照协议**：
  1. 当系统未启用无障碍服务（`AccessibilityManager.isEnabled() == false`）或窗口带 `LNV_PLATFORM_WINDOW_NO_A11Y` 时，**完全不生成快照、不挂载语义观察者，零分配、零每帧开销**；
  2. 当无障碍服务启用时，Lunivect 线程在每次 `lnv_ui_update` 结束且语义树存在变更时，在锁外构建一份**不可变引用计数语义快照**（扁平节点数组、虚拟 ID、角色、标签、状态、物理像素边界、密码字段按 `RFC-0023` §4.3 脱敏、子节点区间索引），再通过一把**极小互斥锁（`LnvMutex`）**保护且**仅保护**两个 O(1) 操作：（a）Java 主线程“读取当前快照指针并递增引用计数”；（b）Lunivect 线程“将当前快照指针替换为新快照”。锁内绝不执行节点读取、快照构建、引用计数归零释放、JNI 或回调（旧快照释放与树遍历均在锁外进行），从而彻底消除“先读指针后增引用”的 UAF 竞态。**不违反 §3.1.1 死锁预防规则**：持有该极小互斥锁期间，任一线程绝不等待另一线程、绝不获取第二把锁，仅做数条内存指令即刻解锁；
  3. `AccessibilityNodeProvider.performAction` 不直接改写 UI，而是核对快照中该节点是否声明了对应动作位，若支持则将动作请求经 `lnv_ui_post` + `lnv_platform_wake` 异步派发回 Lunivect 线程执行并返回 `true`。

### 3.2 生命周期状态机（Pause ≠ Background，表面销毁 ≠ 设备丢失）

Android 的 `onPause` / iOS 的 `applicationWillResignActive` 表示窗口失焦或被系统半透明浮窗/分屏遮挡，此时**应用仍然可见，绝非进入后台**；真正的后台边界是 Android `onStop` 与 iOS `applicationDidEnterBackground`。同时，Android 的 `onNativeWindowDestroyed` 只销毁 `ANativeWindow`，**不销毁** `VkDevice` / `EGLContext`。

| 平台回调 | Lunivect 事件序列 | `LnvApp` 内部动作 |
|---|---|---|
| Android `onNativeWindowCreated` / iOS `viewDidAppear` | `LNV_EVENT_SURFACE_CREATED` → `LNV_EVENT_WINDOW_RESIZED` → `LNV_EVENT_INSETS_CHANGED` | 创建/重建 `LnvGpuSwapchain`，标记重绘，按需恢复 `AChoreographer` / `CADisplayLink` |
| Android `onNativeWindowDestroyed` | `LNV_EVENT_SURFACE_DESTROYED`（Java 主线程同步等待完成） | `lnv_gpu_wait_idle(dev)` → 仅销毁 `LnvGpuSwapchain`；**保留** `LnvGpuDevice`、Render2D/3D、纹理/缓冲/管线与 `LnvUi` 树；取消帧回调；通知 Java 主线程释放 |
| Android `onPause` / iOS `willResignActive` | **仅 `LNV_EVENT_WINDOW_FOCUS_LOST`** | **保持渲染与帧节拍**（窗口仍可见，如分屏/通知栏/权限弹窗），不发后台事件，不销毁交换链 |
| Android `onStop` / iOS `didEnterBackground` | `LNV_EVENT_WILL_ENTER_BACKGROUND` → `LNV_EVENT_DID_ENTER_BACKGROUND`（Android Java 主线程最长同步等待 2 s） | 停止提交新 GPU 帧，在回调返回前完成 `lnv_gpu_wait_idle` 排空在途 GPU 工作（iOS 强制避免后台提交 Metal 崩溃）；暂停 `AChoreographer` / `CADisplayLink`；通知应用保存状态 |
| Android `onStart` / iOS `willEnterForeground` | `LNV_EVENT_WILL_ENTER_FOREGROUND` | 准备恢复前台状态（待表面就绪后恢复呈现） |
| Android `onResume` / iOS `didBecomeActive` | 若此前在后台先发 `LNV_EVENT_DID_ENTER_FOREGROUND`，随后发 `LNV_EVENT_WINDOW_FOCUS_GAINED`（iOS 上 `DID_ENTER_FOREGROUND` 在 `willEnterForeground` 之后的第一次显示回调就发，不等 `didBecomeActive`：来电或控制中心盖着时窗口已经看得见，2026-12-30） | 恢复活动焦点与按需帧节拍 |
| Android `onTrimMemory` / iOS `didReceiveMemoryWarning` | `LNV_EVENT_LOW_MEMORY` | `LnvTextEngine` / `LnvRender2D` 可选清理可重建字形/临时缓存；应用收到通知释放可再生资产 |

### 3.3 `SURFACE_DESTROYED` 无表面窗口期各 API 返回值精确契约

本 RFC **不新增错误码**，严格复用 `include/lunivect/core/base.h` 既有错误码（无表面期复用 `LNV_ERR_BUSY`，与 `include/lunivect/gpu.h` 最小化窗口约定完全一致）。在 `LNV_EVENT_SURFACE_DESTROYED` 之后、下一次 `LNV_EVENT_SURFACE_CREATED` 之前的无表面期间：

| API | 返回类型 | 返回值 / 行为 | 说明 |
|---|---|---|---|
| `lnv_platform_window_native_surface(w, &surf)` | `LnvResult` | **`LNV_ERR_BUSY`**（清零 `*surf`） | 表面当前不可用，不返回悬空 `ANativeWindow*` |
| `lnv_gpu_swapchain_create`（对无表面窗口） | `LnvResult` | **`LNV_ERR_BUSY`** | 须等待 `LNV_EVENT_SURFACE_CREATED` |
| `lnv_gpu_swapchain_acquire` / `present` / `resize`（若调用方仍误持旧交换链） | `LnvResult` | **`LNV_ERR_BUSY`** | 表面当前不可呈现（同 `gpu.h` 最小化约定）；**不触发** `LNV_ERR_DEVICE_LOST` |
| `lnv_gpu_buffer_create` / `texture_create` / `pipeline_create` / 离屏渲染 | `LnvResult` | **`LNV_OK`**（正常执行） | `LnvGpuDevice` 持续有效（仅真实 `VK_ERROR_DEVICE_LOST` / `EGL_CONTEXT_LOST` 才返回 `LNV_ERR_DEVICE_LOST`）；注：iOS 进入 `WILL_ENTER_BACKGROUND` 后禁止向 Metal 提交新命令 |
| `lnv_platform_poll_event(p, &ev)` | `bool` | **`true` / `false`**（正常非阻塞出队） | 事件泵正常运转 |
| `lnv_platform_wait_event(p, timeout_ns, &ev)` | `bool` | **`true` / `false`**（正常阻塞等待或唤醒返回） | 休眠等待生命周期/唤醒事件，不空转 |
| `lnv_ui_update(ui)` | `LnvResult` | **`LNV_OK`** | 投递任务、定时器、动画与 UI 状态正常推进 |
| `lnv_app_poll(app, &quit)` | `LnvResult` | **`LNV_OK`**（**严格非阻塞**，跳过呈现） | 仅处理待决事件，不睡眠、不获取交换链、不调用 `frame` 回调 |
| `lnv_app_run(app)` | `LnvResult` | Android：**`LNV_OK`**（挂起呈现并阻塞等待唤醒/生命周期事件，不视为错误退出）；iOS：**`LNV_ERR_UNSUPPORTED`**（见 §3.1.2） | 仅 `lnv_app_run` 阻塞睡眠，静止零空转 |

---

## 4. 移动端单原生窗口、全面屏 Insets 与安全区布局

### 4.1 单原生窗口、覆盖层与 `DockSpace` 跨平台布局保留

- 移动端平台（`LNV_PLATFORM_BACKEND_ANDROID`、`LNV_PLATFORM_BACKEND_IOS`）仅提供**唯一主原生窗口**（`caps_ex.multi_window == false`）。
- `lnv_platform_window_create` / `lnv_window_create`：
  - 首次调用绑定主原生窗口并返回有效句柄；为保障现有桌面应用零修改即可迁移至移动端，`LnvPlatformWindowDesc` / `LnvWindowDesc` 中的桌面专属字段（初始 `width`/`height`、`min_width`/`min_height`/`max_width`/`max_height`、`LNV_PLATFORM_WINDOW_RESIZABLE` / `BORDERLESS` / `ALWAYS_ON_TOP` / `UTILITY` 等窗口提示、图标及 `parent == NULL`）在移动端一律**静默忽略，绝不导致创建失败**；
  - 第二次调用（首个窗口未销毁前）返回 **`LNV_ERR_UNSUPPORTED`**。
- **弹出层、对话框与 `DockSpace`**：
  - `Menu`、`ComboBox` 下拉列表、`Tooltip`、`Dialog`、`Toast` 及触摸文本选择浮动工具栏全部在主表面覆盖层（主 `LnvUi` 覆盖层树）内渲染，绝不创建次级原生窗口；
  - 在移动端，`LnvApp` **不提供 `LnvUiHostServices::create_floating_window` 回调**（置为 `NULL`）。依 `RFC-0023` §2.7（`include/lunivect/ui_pro.h`），`lnv_dock_space_float_panel` 在该回调为 `NULL` 时已直接返回 **`LNV_ERR_UNSUPPORTED`** 且保持面板原停靠位置不变；
  - **`DockSpace` 跨平台布局 JSON 往返保留**：在无 `create_floating_window` 的宿主（移动端）上，当 `lnv_dock_space_load_layout` 加载含 `"floating"` 段的跨平台布局 JSON 时：
    1. 在视觉与交互上将原浮动面板并入默认中心停靠组并记录一条非致命诊断日志（保证所有面板在手机/平板上都可见可用）；
    2. **在 `DockSpace` 内部完整保留原始已校验的 `"floating"` 布局记录**（按 `panel_id` 索引；仅当用户在移动端显式移除或重新停靠该面板时才清除其对应保留记录）；
    3. 当随后在移动端调用 `lnv_dock_space_save_layout` 时，将未改动的原浮动面板记录**原样写回 `"floating"` 段**，避免桌面 ↔ 平板同步同一份工作区布局文件时静默丢失桌面浮动窗配置。

### 4.2 安全区、系统手势区与软键盘 Insets API

Android 15（API 35+）起系统强制 edge-to-edge 全面屏；状态栏、刘海/挖孔、底部导航条、侧边/底部系统手势区与软键盘均覆盖在应用表面之上，iOS 亦同。

```c
/* include/lunivect/platform.h */
typedef struct LnvWindowInsets {
    uint32_t size;           /* = sizeof(LnvWindowInsets) */
    /* Safe area (status bar, cutout/notch, home/nav bar), DIP >= 0 */
    float    safe_left;
    float    safe_top;
    float    safe_right;
    float    safe_bottom;
    /* Soft keyboard (IME) occluded area from window edges, DIP >= 0 */
    float    ime_left;
    float    ime_top;
    float    ime_right;
    float    ime_bottom;
    /* System gesture exclusion zones (edge-back / home swipe), DIP >= 0 */
    float    gesture_left;
    float    gesture_right;
    float    gesture_bottom;
    bool     ime_visible;
    uint8_t  _pad[3];
} LnvWindowInsets;

LNV_INLINE LnvWindowInsets lnv_window_insets_default(void)
{
    LnvWindowInsets in;
    in.size = (uint32_t)sizeof(LnvWindowInsets);
    in.safe_left = 0.0f;
    in.safe_top = 0.0f;
    in.safe_right = 0.0f;
    in.safe_bottom = 0.0f;
    in.ime_left = 0.0f;
    in.ime_top = 0.0f;
    in.ime_right = 0.0f;
    in.ime_bottom = 0.0f;
    in.gesture_left = 0.0f;
    in.gesture_right = 0.0f;
    in.gesture_bottom = 0.0f;
    in.ime_visible = false;
    in._pad[0] = 0u;
    in._pad[1] = 0u;
    in._pad[2] = 0u;
    return in;
}

/**
 * Query current safe-area, soft-keyboard, and system-gesture insets for `window` (in DIP).
 * On desktop backends without cutouts/IME/gesture overlays, all values are 0 and `ime_visible = false`.
 * @thread platform-thread
 * @ownership Borrows `window`; writes into caller-owned `out_insets` within `out_insets->size`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or size < sizeof(uint32_t)), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_get_insets(const LnvPlatformWindow *window,
                                                 LnvWindowInsets *out_insets);
```

- Android 从 `WindowInsetsCompat` 读取 `Type.systemBars() | Type.displayCutout()`（写入 `safe_*`）、`Type.ime()`（写入 `ime_*` 与 `ime_visible`）及 `Type.systemGestures()`（写入 `gesture_left/right/bottom`，供 `Slider`/侧边抽屉避让系统返回手势）；iOS 从 `UIView.safeAreaInsets`、底部 Home Indicator 区域及 `UIKeyboardWillChangeFrameNotification` 读取。任一字段变化时平台派发 `LNV_EVENT_INSETS_CHANGED`。

### 4.3 `LnvUi` 安全区默认排版行为与单一专用设置接口

`Lunivect::UI` 不依赖 `Platform`，在 `include/lunivect/ui.h` 中仅提供唯一一组专用 insets 接口：

```c
/* include/lunivect/ui.h */
typedef uint32_t LnvSafeAreaMode;
#define LNV_SAFE_AREA_AUTO   0u /* 默认：根背景铺满全屏，根内容区自动内缩到安全区内 */
#define LNV_SAFE_AREA_MANUAL 1u /* 手动：根内容区铺满全屏，由应用读取 insets 自行排版 */

typedef struct LnvUiSafeInsets {
    uint32_t     size;        /* = sizeof(LnvUiSafeInsets) */
    LnvThickness safe;        /* DIP >= 0 */
    LnvThickness ime;         /* DIP >= 0 */
    LnvThickness gesture;     /* left/right/bottom system gesture margins (top = 0), DIP >= 0 */
    bool         ime_visible;
    uint8_t      _pad[3];
} LnvUiSafeInsets;

LNV_INLINE LnvUiSafeInsets lnv_ui_safe_insets_default(void)
{
    LnvUiSafeInsets s;
    s.size = (uint32_t)sizeof(LnvUiSafeInsets);
    s.safe = lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f);
    s.ime = lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f);
    s.gesture = lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f);
    s.ime_visible = false;
    s._pad[0] = 0u;
    s._pad[1] = 0u;
    s._pad[2] = 0u;
    return s;
}

/**
 * Push the latest safe-area, soft-keyboard, and system-gesture insets into `ui` (DIP).
 * Called by `LnvApp` on `LNV_EVENT_INSETS_CHANGED` or by embedded hosts.
 * @thread owner-thread
 * @ownership Borrows `ui` and `insets`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_safe_insets(LnvUi *ui, const LnvUiSafeInsets *insets);

/**
 * Query the current insets previously applied via `lnv_ui_set_safe_insets`.
 * @thread owner-thread
 * @ownership Borrows `ui`; writes `*out_insets` within `out_insets->size`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_get_safe_insets(const LnvUi *ui, LnvUiSafeInsets *out_insets);

/**
 * Select automatic (default) or manual safe-area layout mode on `ui`.
 * @thread owner-thread
 * @ownership Borrows `ui`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_safe_area_mode(LnvUi *ui, LnvSafeAreaMode mode);
```

- **安全区排版不变量**：
  1. **默认自动模式（`LNV_SAFE_AREA_AUTO`）**：根节点的背景画刷铺满整个物理视口（edge-to-edge），而根节点的子内容排版区域自动内缩至 `[safe.left, safe.top, viewport_w - safe.right, viewport_h - safe.bottom]`——既有桌面应用无需任何代码改动即可在全面屏手机上正确避开刘海与手势条。
  2. **手动模式（`LNV_SAFE_AREA_MANUAL`）**：根内容区铺满整个视口，应用自行调用 `lnv_ui_get_safe_insets` 或 `lnv_platform_window_get_insets` 布置边缘控件。自写控件在 `measure`、`arrange` 里问过边距的，边距一变就只重排它们，两种模式都一样（KI-2272）。
  3. **覆盖层强制受保护**：无论 `AUTO` 还是 `MANUAL` 模式，**弹出层（`Popup`、`Menu`、`ComboBox` 下拉列表、文本选择浮动工具栏）、`Dialog` 与 `Toast` 始终约束在安全区内，并且同时避让软键盘（`ime`）遮挡区**。

---

## 5. 软键盘文本编辑协议、触摸选词复制与键盘自动避让

### 5.1 软键盘配置与光标附近文本镜像（UI → Platform）

移动端软键盘（Gboard、iOS 键盘、CJK/韩/日/印度语输入法、自动纠错、划行输入、语音听写与跨词退格）需要操作系统 `InputConnection`（`GameTextInput` / `UITextInput`）读取光标附近上下文、选区与组合区间，并对指定区间做替换编辑。

```c
/* include/lunivect/core/event.h（共享给 UI 与 Platform，同 LnvSystemCursor / LnvWindowHit，
 * 避免 UI 依赖 Platform；核心内引入 lunivect/core/math.h 获取 LnvRect） */
#define LNV_TEXT_INPUT_MAX_MIRROR_BYTES 4096u

typedef uint32_t LnvTextInputKind;
#define LNV_TEXT_INPUT_DEFAULT   0u
#define LNV_TEXT_INPUT_EMAIL     1u
#define LNV_TEXT_INPUT_URL       2u
#define LNV_TEXT_INPUT_NUMBER    3u /* integer keypad */
#define LNV_TEXT_INPUT_DECIMAL   4u /* signed decimal keypad (SpinBox) */
#define LNV_TEXT_INPUT_PASSWORD  5u /* disables suggestions/autocorrect; placeholder-only mirror */
#define LNV_TEXT_INPUT_SEARCH    6u
#define LNV_TEXT_INPUT_MULTILINE 7u /* TextArea: enter inserts newline */

typedef uint32_t LnvTextInputAction;
#define LNV_TEXT_ACTION_DEFAULT 0u
#define LNV_TEXT_ACTION_DONE    1u
#define LNV_TEXT_ACTION_NEXT    2u
#define LNV_TEXT_ACTION_SEARCH  3u
#define LNV_TEXT_ACTION_SEND    4u
#define LNV_TEXT_ACTION_GO      5u

typedef struct LnvTextInputConfig {
    uint32_t           size;              /* = sizeof(LnvTextInputConfig) */
    bool               enabled;
    bool               autocorrect;
    uint8_t            _pad[2];
    LnvTextInputKind   kind;
    LnvTextInputAction action;
    LnvRect            caret_dip;         /* active caret/selection anchor in window DIP */
    /* Nearby-cursor text mirror for mobile IME synchronization (all offsets in UTF-8 bytes) */
    const char        *mirror_utf8;       /* NULL when disabled or empty; <= 4096 bytes, grapheme-aligned */
    uint32_t           mirror_len;        /* byte length of mirror_utf8 (<= LNV_TEXT_INPUT_MAX_MIRROR_BYTES) */
    uint32_t           mirror_origin_byte;/* UTF-8 byte offset of mirror_utf8[0] in full document */
    uint32_t           selection_start;   /* UTF-8 byte offset in mirror_utf8 */
    uint32_t           selection_end;     /* UTF-8 byte offset in mirror_utf8 (>= selection_start) */
    int32_t            composing_start;   /* UTF-8 byte offset in mirror_utf8 (-1 = no composition) */
    int32_t            composing_end;     /* UTF-8 byte offset in mirror_utf8 (-1 = no composition) */
    uint64_t           revision;          /* monotonic per-session revision incremented ONLY on UI/platform divergence or idle re-windowing */
} LnvTextInputConfig;

LNV_INLINE LnvTextInputConfig lnv_text_input_config_default(void)
{
    LnvTextInputConfig c;
    c.size = (uint32_t)sizeof(LnvTextInputConfig);
    c.enabled = false;
    c.autocorrect = true;
    c._pad[0] = 0u;
    c._pad[1] = 0u;
    c.kind = LNV_TEXT_INPUT_DEFAULT;
    c.action = LNV_TEXT_ACTION_DEFAULT;
    c.caret_dip = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    c.mirror_utf8 = NULL;
    c.mirror_len = 0u;
    c.mirror_origin_byte = 0u;
    c.selection_start = 0u;
    c.selection_end = 0u;
    c.composing_start = -1;
    c.composing_end = -1;
    c.revision = 0ull;
    return c;
}

/* include/lunivect/platform.h */
/**
 * Extended text-input activation with soft-keyboard hints and nearby-cursor text mirror.
 * Existing `lnv_platform_window_set_text_input(window, enabled, caret)` remains ABI-stable
 * and forwards with DEFAULT hints and empty mirror.
 * @thread platform-thread
 * @ownership Borrows `window` and `cfg` (including `cfg->mirror_utf8`) for the duration of the call.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (mirror_len > 4096), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_text_input_ex(LnvPlatformWindow *window,
                                                        const LnvTextInputConfig *cfg);

/* include/lunivect/ui.h */
/**
 * Widget-side extended text-input activation (local DIP `cfg->caret_dip`, converted to viewport DIP
 * by UI and forwarded to `LnvUiHostServices::set_text_input_ex` or legacy `set_text_input`).
 * @thread owner-thread
 * @ownership Borrows `self` and `cfg` for the duration of the call.
 * @stability experimental
 */
LNV_API void lnv_widget_set_text_input_ex(const LnvWidgetSelf *self, const LnvTextInputConfig *cfg);
```

### 5.2 双向同步协议、UTF-8/UTF-16 转换、密码脱敏与宿主钩子

1. **镜像窗口构造与空闲重滑窗（UI → Platform）**：
   - 软键盘会话开启时，聚焦的可编辑控件以光标/选区为中心截取不超过 **`4096` 字节**的 UTF-8 镜像切片，前后截断点**严格落在 Unicode 扩展字素簇（Extended Grapheme Cluster，UAX #29）边界**，随初始 `revision` 下发 `LnvTextInputConfig`。
   - **重滑窗时机限制**：当光标接近 4 KiB 镜像边界需要移动镜像窗口（re-windowing）时，**仅当当前无活跃组合串（`composing_start < 0`）且最近 500 ms 内无编辑事件时**才递增 `revision` 并重发新镜像窗口，避免快速输入中途触发窗口重切导致丢字。“接近”是光标离截断处不到 256 字节，或镜像已经写满 4 KiB。平台的副本放得下 8 KiB；一直不停手、写到 7 KiB 时不再等待（KI-2290）。定时器在一次更新里先于事件，所以换之前还要看队列里有没有没处理的编辑，有就当作还在打字（KI-2269）。
2. **区间替换事件与高速连打不丢字协议（Platform → UI：`LNV_EVENT_TEXT_REPLACE`）**：
   - 当 Android `GameTextInput` / iOS `UITextInput` 执行输入、纠错、组合、删除或移动选区时，平台层**立即将该次编辑应用到平台侧自身维护的镜像副本**，并发出 `LNV_EVENT_TEXT_REPLACE`（`ev.u.text_replace`，见 §2.2），语义为：“基于版本号 `revision` 的当前镜像，将 UTF-8 字节区间 `[replace_start, replace_end)` 替换为 `text`，编辑后的新选区为 `[selection_start, selection_end)`、新组合区间为 `[composing_start, composing_end)`（`-1, -1` 表示无组合）”。在 UI 未发生分歧前，平台后续连续发出的编辑**沿用同一个 `revision`**，偏移量依次基于更新后的平台镜像递增计算，从而允许输入法以任意速度连续连打而无须逐字符往返确认。
   - **同版本原样应用不递增 `revision`**：当 `LnvUi` 收到版本号匹配的 `LNV_EVENT_TEXT_REPLACE` 并将其原样应用到控件文档与镜像后，UI **绝不递增 `revision`，也绝不回发镜像**。
   - **同一次编辑只发一种事件**：会话由 `set_text_input_ex` 开启且携带镜像（`mirror_utf8 != NULL`）时，平台对每次编辑**仅发 `LNV_EVENT_TEXT_REPLACE`**，不得再同时发 `LNV_EVENT_TEXT_INPUT` / `LNV_EVENT_TEXT_EDITING`；会话由旧接口 `set_text_input` 开启（或未携带镜像）时，平台**仅发 `LNV_EVENT_TEXT_INPUT` / `LNV_EVENT_TEXT_EDITING`**。UI 侧叠加一层防护：镜像会话活跃期间，聚焦控件收到的 `LNV_EVENT_TEXT_INPUT` / `LNV_EVENT_TEXT_EDITING` 静默丢弃（物理按键产生的 `KEY_DOWN` 照常处理）。
   - **仅更新光标矩形 vs 完整重同步**：布局变化、滚动、`ime_pan_y` 变化以及不分歧的 `LNV_EVENT_TEXT_REPLACE` 之后，UI 仅上报新的 `caret_dip`（沿用当前 `revision`，`mirror_utf8 = NULL`、`mirror_len = 0`），不递增 `revision`、不重发镜像；平台收到活跃会话下相同 `revision` 的 `set_text_input_ex` 时仅更新光标矩形，**不得调用 `GameTextInput_setState`**，以免打断输入法正在进行的组合。只有下列分歧情形才递增 `revision` 并重发镜像。
   - **仅在分歧时递增 `revision` 并重同步**：只有当 UI 侧状态与平台镜像发生**分歧**（例如应用代码改写文本、撤销/重做、输入被 `maxLength`/校验器过滤或截断、用户通过点击/方向键外部移动光标或选区，或满足第 1 条空闲 500 ms 无组合重滑窗条件）时，UI 才递增 `revision` 并下发最新镜像；仅此时，队列中仍携带旧 `revision` 的迟到 `LNV_EVENT_TEXT_REPLACE` 才会被丢弃。例外是只换了窗口、文字没有变（第 1 条）：带着换之前那个 `revision` 的编辑按旧窗口的位置照做，然后再发一次镜像，不丢字；键盘开始按新窗口写以后，旧的就不再收（KI-2269）。
   - **应用换了文字以后才到的字**（KI-2296）：聊天程序发送以后清空输入框，用户接着打字，键盘可能还没听说清空。旧 `revision` 的编辑在下面几条**都**成立时收下，其余照旧丢掉：
     1. 它带的 `revision` 比最后一次改掉文字的那一份旧，而且还是同一次得到焦点。只是光标或选区动过、文字没有换，不算，照旧丢掉。改文字的可以是应用、撤销、粘贴、键盘以外的任何一方。
     2. 和它自己那一份比只多了字，一个都没少。只要有一次编辑删掉或换掉了那一份里原来的字，那一份从此作废，后面再来的也不收。
     3. 多出来的字放在现在的光标处，有选中就替换选中的。接着改这些新字（拼音变成汉字、删掉刚打的）算在它们自己身上，不算“少了字”。应用又换了一次文字，它们就跟着没了，再改它们等于第 2 条的作废。
     4. 正在拼写的一段如果跨着旧字和新字，只有新字那一半接着拼写，随新镜像的 `composing_start`、`composing_end` 交回键盘，不当成已经确定的字。
     5. 收下以后总是发一份新镜像。因 `maxLength` 等没有原样放进去的，那一份作废。

     密码框一样，位置按字符数。这条规则在控件里（`lnv_te_late_place_`），所有平台共用。
3. **统一 UTF-8 偏移与平台 UTF-16 换算**：
   - 公共协议中全部偏移（`selection_*`、`composing_*`、`replace_*`）**一律为 UTF-8 字节偏移**（与 `LnvTextEditingEventData` 及 `RFC-0023` 一致）；Android 与 iOS 平台后端负责与系统 UTF-16 码元偏移双向无损换算（正确处理代理对）。
4. **`RFC-0026` §2.3 会话代数规则同样适用**：
   - `LNV_EVENT_TEXT_REPLACE` 完全纳入 `RFC-0026` §2.3 的 `text_input_epoch`、`text_input_started_ns`、失焦提交截止点以及 `A → B → A` 过期事件静默丢弃契约；关闭或切换输入会话后滞留的旧 `LNV_EVENT_TEXT_REPLACE` 必须静默丢弃且不得关闭新会话。
   - **Android 的三处补充（2026-12-31）**：退格键删多少由系统自己的规则定（`TextKeyListener`，和系统的文本框一样），`GameTextInput` 只删一个码点，会把国旗、家庭删成半个；输入法只移动光标、不改字时 `GameTextInput` 不说，由 `LnvSystem` 看着选区补报；没有镜像的会话里删掉几个字就发几次 `LNV_KEY_BACKSPACE`（`KI-2115`）。
   - 输入法和 UI 不在同一个线程的平台（Android）上，镜像交到输入法手里之前，它报来的改动仍以旧镜像为准。后端要知道每次改动依据的是哪一份镜像。依据上一份、而且还是同一个控件的（会话没有关过，`revision` 正好多一），后端在它留着的上一份上算出这次编辑，带着上一份的 `revision` 交给控件，要不要由控件定（第 2 条的两个例外）；其余一律丢弃（KI-2259、KI-2273）。还没有被键盘取走就被换掉的镜像，键盘不可能写过，不占“上一份”的位置（KI-2296）。
5. **密码字段红线（对齐 `RFC-0023` §4.3）**：
   - 当控件为密码输入态（`LNV_TEXT_INPUT_PASSWORD` / `LNV_SEM_FLAG_IS_PASSWORD`）时，`mirror_utf8` **严格按 Unicode 码点 1:1 映射为占位字符 `'*'`**（1 个 Unicode 码点严格对应 1 个 `'*'` 字节，上限 4 KiB），保证光标/选区偏移映射直接无歧义且退格正常；**密码明文绝不离开控件**（绝不传入 `mirror_utf8`、OS IME 词库/缓存、剪贴板或无障碍快照）。
6. **桌面行为不变与 `host` 后端尾扩展**：
   - 桌面 SDL3 后端行为保持完全不变（继续使用既有 `TEXT_INPUT` / `TEXT_EDITING` 与光标矩形，忽略镜像字段）。
   - `LnvPlatformHostServices`（`LNV_PLATFORM_HOST_SERVICES_SIZE_1_0` 保持冻结）与 `LnvUiHostServices` 在尾部追加可选回调（通过 `LNV_DESC_HAS` 判定，默认 `NULL`）：
     ```c
     /* LnvPlatformHostServices tail addition (platform.h): */
     LnvResult (*set_text_input_ex)(void *user, uint32_t window_id, const LnvTextInputConfig *cfg);

     /* LnvUiHostServices tail addition (ui.h): */
     LnvResult (*set_text_input_ex)(void *user, LnvViewportId viewport, const LnvTextInputConfig *cfg);
     ```
     未提供 `set_text_input_ex` 时自动回退调用既有 `set_text_input` / `set_text_input_viewport`（传递 `cfg->enabled` 与 `cfg->caret_dip`）。

### 5.3 触摸文本选择、拖柄与浮动工具栏

- **适用控件**：`TextField`、`TextArea` 及可选择文本（`selectable == true` 的 `Text` 与 `RichText`）。
- **交互规范**：
  1. **长按选词**：触摸长按（500 ms 且位移 ≤ 8 dp）选中触点下的词（按 UAX #29 词边界切分），在选区起止两端显示**两个选择拖柄**，并在选区上方弹出**浮动工具栏**；
  2. **光标拖柄**：单击可编辑控件放置光标时显示单个**光标拖柄**以便精细拖动定位；轻点光标拖柄切换浮动工具栏；
  3. **拖柄热区 ≥ 48 dp**：两个选择拖柄与光标拖柄的触摸命中区均**不少于 `48 × 48 dp`**；
  4. **浮动工具栏**：以主表面覆盖层弹出，自动贴合选区上方（贴近 `safe.top` 时翻转至选区下方），严格保持在安全区内且避开软键盘；提供 **剪切（Cut）、复制（Copy）、粘贴（Paste）、全选（Select All）**（文案复用 `RFC-0023` §8.3 `LNV_UI_STR_CUT` / `COPY` / `PASTE` / `SELECT_ALL` 可覆写表；只读可选文本仅显示复制与全选）；
  5. **密码字段限制**：密码输入框的浮动工具栏**仅提供粘贴（Paste）与全选（Select All）**，严禁显示或执行剪切与复制。

### 5.4 软键盘自动滚动避让（基于控件上报光标矩形，不硬编码控件类型）

当 `ime_visible == true` 且 `ime.bottom > 0` 时，`LnvUi` **不硬编码任何控件类型列表**，而是统一消费**当前获得焦点的控件通过 `lnv_widget_set_text_input` / `set_text_input_ex` 上报的活跃光标矩形 `caret_dip`**（因此 `TextField`、`TextArea`、`SpinBox`、可编辑 `ComboBox`、`TreeView` 内联编辑器、`CodeEditor` 及任意自定义可编辑控件均自动生效）：

1. 取活跃光标矩形底边 `target_bottom = caret_dip.y + caret_dip.h`（视口 DIP），令可视安全底边 `visible_bottom = viewport_h - ime.bottom - 12.0f`。
2. 若 `target_bottom > visible_bottom`（光标被软键盘遮挡），沿聚焦节点祖先链找最近可垂直滚动的 `ScrollView`，临时增加其底部内容留白 `ime.bottom` 并递增 `scroll_y` 使 `target_bottom <= visible_bottom`（同时保证 `caret_dip.y >= safe.top + 8.0f`）。
3. 若无祖先可垂直滚动容器，`LnvUi` 对根内容视口应用受限垂直避让平移 `ime_pan_y = -min(target_bottom - visible_bottom, ime.bottom)`（命中测试、光标矩形与绘制共享同一变换）。
4. 当 `ime_visible` 变为 `false` 或文本输入关闭时，清除临时留白与 `ime_pan_y` 并夹紧滚动偏移回合法范围。

### 5.5 iOS 上怎么接（2026-12-30 修订，`T7-IOS-01` 第 3 批）

写 `src/platform/ios_keyboard.m` 时定下来的。和系统无关的规则在 `mobile_text.c`、`mobile_input.c`，桌面上用 `mobile.*` 测。

1. **系统问的都从镜像答**。位置按 UTF-16 数。只有光标的矩形是知道的，别处返回空矩形；上下移动、某一点是第几个字，返回 `nil`，不猜。不装 `UITextInteraction`，所以系统不画光标、选区和放大镜。
2. **谁先谁后**：从系统来的编辑不告诉 `inputDelegate`；应用自己改了文字或光标才告诉，而且在换上新镜像之前先判断变的是文字还是只有选区（`lnv_mobile_text_news_`）。它在这期间反过来发的编辑不理。
3. **回车和 Tab**：单行框里软键盘的回车是 `LNV_KEY_RETURN` 的按下和松开，多行框里插入 `"\n"`；制表符是 `LNV_KEY_TAB`。Android 的动作键照此（`KI-2263`）。应用独占的键之后紧跟着的文字，先让应用处理完那个键，不然会插在旧的光标处。
4. **硬件键盘**：没有文字会话时所有键给应用。编辑时，字符键两边都给；回车、Tab、Esc、方向键、功能键、带 Command 或 Control 的只给应用；不带这些的 Backspace 只给输入法（韩文要它拆字）；换输入法的键只给系统。组合时所有键只给输入法。系统不给重复：按住 400 毫秒以后每 40 毫秒一次，迟到了只补一次；松手、失去焦点、进后台时全部松开。硬件键盘的回车不经过系统，所以最后一个词不会被自动更正。
5. **按住空格移动光标**：后端不知道一行有多长，所以不算位置，而是看着走：离手指还差半个字以上就发一个左或右方向键，下一帧看控件报的光标到了哪里；多行框里上下也一样。光标跨过手指就停；到了行尾也停，不绕到下一行；手指在框的边上时每 45 毫秒走一步。手指拖出头以后一往回走，就从光标现在的地方接着跟，多走的那段不用还（KI-2283）；上下经过短的一行，横向的位置留着。这期间不把光标的移动告诉系统，松手时补一次，否则系统会结束这次拖动。
6. **密码**：会话是密码时，系统刚交来的字在控件重报镜像之前也先换成 `*`。
7. **键盘的种类**：数字用只有数字的键盘，它没有回车键，所以写了 `action` 时换成数字和标点；小数总用数字和标点，因为小数键盘没有负号。拼写检查关（没有人画那条红线），行内预测关（它对系统来说是组合中的文字）。
8. **高度**：只有和屏幕一样宽、贴着底边的键盘算遮挡，接着硬件键盘时的快捷栏也算；浮动的、拆开的不算。动画的曲线不公开，所以让一个看不见的视图跟系统的键盘用同一条曲线变高，每帧读它现在的高度。用户自己收起键盘以后，要碰了屏幕才再弹出。
9. **`TextField` 的三个新属性**，两个系统都用：`keyboard`（`text`、`email`、`url`、`number`、`decimal`、`search`）、`enterKey`（`default`、`done`、`next`、`search`、`send`、`go`）、`autocorrect`；`TextArea` 有 `autocorrect`。§5.1 的配置以前只能由自己写的控件给。`enterKey` 是 `next` 时回车到下一个控件，是 `done` 时收起键盘；`onSubmit` 里设 `handled` 就都不做。有焦点时改 `password` 或这三个，会话马上跟着变。
10. **删除键**（2026-12-31，KI-2284）：键盘先往回数一个 UTF-16 单位、选中、再叫 `deleteBackward`，所以选区的头尾可能在一个字的中间，要扩到整个字。什么算一个照系统的输入框：U+0530 到 U+194F 一个码位一个码位删，别的按用户看见的一个删。规则是 `lnv_mobile_text_back_`，对不对由检查程序和 `UITextField` 对照。桌面上的 Backspace 不变（§3 的 `MOVE_PREV`，RFC-0008）。
11. **查毛病用的跟踪**：系统叫了哪个函数、从几到几、多长，写成 `LNV_LOG_TRACE`、模块 `ime`；从不写内容，密码框只写函数名。

---

## 6. 返回手势与预测性返回（`LNV_EVENT_BACK_REQUESTED`）

1. **Android 接入**：
   - API 33+ 注册 `OnBackInvokedCallback`（API 34+ 用 `OnBackAnimationCallback` 派发 `PREDICTIVE_START` → `PREDICTIVE_PROGRESS` → `PREDICTIVE_CANCEL` / `COMMIT`）；
   - API 26–32 拦截 `KEYCODE_BACK`（`ACTION_UP`）转为 `LNV_BACK_COMMIT`。
2. **拦截开关与 App 内部返回栈声明**：
   ```c
   /* include/lunivect/platform.h */
   /**
    * Enable or disable intercepting system back navigation on `window` (Android).
    * When `intercept == true`, the OS suppresses its default back action and delivers
    * `LNV_EVENT_BACK_REQUESTED`. When `false`, Android 14+ performs the native
    * predictive-back-to-home animation directly.
    * @thread platform-thread
    * @ownership Borrows `window`.
    * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (desktop / iOS), or LNV_ERR_WRONG_THREAD.
    * @stability experimental
    */
   LNV_API LnvResult lnv_platform_window_set_back_intercept(LnvPlatformWindow *window, bool intercept);

   /* include/lunivect/app.h */
   /**
    * Declare whether the application currently holds an internal back-navigation stack.
    * `LnvApp` computes platform intercept state automatically as:
    *     intercept = (ui_has_open_popup_or_overlay) || (app_has_back_stack)
    * and updates `lnv_platform_window_set_back_intercept` whenever either term changes.
    * @thread app-thread
    * @ownership Borrows `app`.
    * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
    * @stability experimental
    */
   LNV_API LnvResult lnv_app_set_has_back_stack(LnvApp *app, bool has_back_stack);
   ```
3. **手势归属锁定与路由规则（OQ-2 定案）**：
   - 在一次返回手势**开始时刻**（收到 `LNV_BACK_PREDICTIVE_START`，或无预测起始直接收到 `LNV_BACK_COMMIT` 时），`LnvApp` 锁定本次手势的归属对象：
     - **归属 UI**：若开始时刻 `LnvUi` 存在打开的弹出层/覆盖层（`Menu`、`ComboBox` 弹层、模态 `Dialog`、触摸选择工具栏），则**整次手势的全部阶段（`START`/`PROGRESS`/`CANCEL`/`COMMIT`）均归属 UI，应用不收到任何阶段**；到 `LNV_BACK_COMMIT` 时由 `LnvUi` 关闭最上层覆盖层。
     - **归属应用**：仅当开始时刻无覆盖层打开时，**整次手势的全部阶段**均经 `LnvAppCallbacks::event` 交付给应用。在 `LNV_BACK_COMMIT` 阶段：
       - 若 `LnvAppCallbacks::event` 返回 **`true`**，表示应用已消费（例如弹出内部页面）；
       - 若 `LnvAppCallbacks::event` 返回 **`false`**，因 `intercept == true` 时系统已抑制默认动作，`LnvApp` 将 Activity 移入后台（Android `moveTaskToBack(true)`），**不销毁 Activity**，保留应用内存与 GPU 状态。

---

## 7. 移动端文件选择与 SAF / 安全作用域描述符读写

Android 10+ 分区存储下，系统文件选择器（SAF `ACTION_OPEN_DOCUMENT` / `ACTION_CREATE_DOCUMENT`）返回 `content://...` URI，底层只能经 `ContentResolver.openFileDescriptor(uri, mode)` 获得 `ParcelFileDescriptor`，**不存在可 `fopen()` 的 POSIX 路径**。iOS `UIDocumentPickerViewController` 返回安全作用域 URL（须配对 `startAccessingSecurityScopedResource` / `stopAccessingSecurityScopedResource`）。

1. **文件对话框事件标志与 1.0 文件夹选择限制**：
   - 移动端通过 `LNV_EVENT_FILE_DIALOG` 在 `paths[]` 返回 UTF-8 URI 字符串，并在 `LnvFileDialogEventData::flags`（§2.2）置位 **`LNV_FILE_DIALOG_FLAG_OPAQUE_URI`**，明确告知调用方不可传给 `fopen()` / `lnv_fs_open()`，须使用下述 `lnv_platform_file_*` 接口；
   - **`LNV_FILE_DIALOG_FOLDER` 在 1.0 移动端（Android 与 iOS）返回 `LNV_ERR_UNSUPPORTED`**（目录树 SAF `DocumentFile` 递归访问留 1.x）。
2. **基于描述符的平台文件接口（`include/lunivect/platform.h`，`@stability experimental`）**：

```c
typedef struct LnvPlatformFile LnvPlatformFile; /* opaque; wraps Android fd / iOS security-scoped fd / desktop fd */

#define LNV_PLATFORM_FILE_READ     0x1u
#define LNV_PLATFORM_FILE_WRITE    0x2u
#define LNV_PLATFORM_FILE_TRUNCATE 0x4u

typedef uint32_t LnvSeekOrigin;
#define LNV_SEEK_SET 0u
#define LNV_SEEK_CUR 1u
#define LNV_SEEK_END 2u

#define LNV_PLATFORM_MAX_URI_BYTES 8192u

/**
 * Open a URI, persisted token (from `lnv_platform_file_persist_uri`), or desktop path returned by
 * `LNV_EVENT_FILE_DIALOG` using OS file descriptors without fabricating a POSIX path.
 *
 * Truncation rule: when `LNV_PLATFORM_FILE_WRITE | LNV_PLATFORM_FILE_TRUNCATE` is set (required for
 * Save dialogs overwriting an existing document), the backend MUST truncate to 0 bytes
 * (Android MUST use mode `"wt"`, never `"w"`, to prevent trailing stale bytes from a larger prior file).
 *
 * @thread any-thread (Android attaches JNI thread if needed; one handle must not be used concurrently)
 * @ownership Caller owns `*out_file` and MUST close it with `lnv_platform_file_close` before
 *            `lnv_platform_destroy` / `lnv_context_destroy`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ACCESS_DENIED, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_LIMIT_EXCEEDED (URI > 8192 bytes), LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_file_open_uri(LnvPlatform *platform, const char *uri_utf8, uint32_t open_flags,
                                             LnvPlatformFile **out_file);

/**
 * Query the human-readable UTF-8 display name (filename) for a URI, persisted token, or path
 * (Android `OpenableColumns.DISPLAY_NAME`, iOS `NSURLNameKey`, desktop basename) for title bars
 * and recent-file lists.
 * @thread any-thread
 * @ownership Borrows `platform` and `uri_utf8`; appends UTF-8 name to `out_name`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ACCESS_DENIED, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_file_display_name(LnvPlatform *platform, const char *uri_utf8,
                                                 LnvStrBuf *out_name);

/**
 * Acquire persistent cross-restart permission for a URI returned by `LNV_EVENT_FILE_DIALOG` and
 * append a storable opaque UTF-8 token to `out_token` (Android: `takePersistableUriPermission` +
 * URI string; iOS: base64 security-scoped bookmark; desktop: canonical path). The returned token
 * is accepted directly by `lnv_platform_file_open_uri` and `lnv_platform_file_display_name`.
 * @thread any-thread
 * @ownership Borrows `platform` and `uri_utf8`; appends UTF-8 token (<= 8192 bytes) to `out_token`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ACCESS_DENIED, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_file_persist_uri(LnvPlatform *platform, const char *uri_utf8,
                                                uint32_t open_flags, LnvStrBuf *out_token);

/**
 * Read up to `size` bytes from `file`. `*out_read == 0` with LNV_OK signals EOF.
 * @thread single-thread-per-handle
 * @ownership Borrows `file` and `buf`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_file_read(LnvPlatformFile *file, void *buf, size_t size, size_t *out_read);

/**
 * Write `size` bytes to `file`, looping on short writes until complete or error.
 * @thread single-thread-per-handle
 * @ownership Borrows `file` and `buf`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (opened read-only), or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_file_write(LnvPlatformFile *file, const void *buf, size_t size, size_t *out_written);

/**
 * Seek within `file` and optionally write the new byte offset into `*out_pos`.
 * @thread single-thread-per-handle
 * @ownership Borrows `file`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (non-seekable stream), or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_file_seek(LnvPlatformFile *file, int64_t offset, LnvSeekOrigin origin,
                                         uint64_t *out_pos);

/**
 * Query total byte size of `file` via fstat / OS metadata.
 * @thread single-thread-per-handle
 * @ownership Borrows `file`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (unknown stream size), or LNV_ERR_IO.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_file_size(LnvPlatformFile *file, uint64_t *out_size);

/**
 * Flush (if writable), close OS descriptor, release iOS security scope if held, and free `file`.
 * NULL is a no-op returning LNV_OK.
 * @thread single-thread-per-handle
 * @ownership Consumes `file`.
 * @return LNV_OK or LNV_ERR_IO (handle is still freed and invalid afterwards).
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_file_close(LnvPlatformFile *file);
```

- **`LnvPlatform` 销毁时仍打开的 `LnvPlatformFile` 契约**：
  - 调用方须在 `lnv_platform_destroy` 之前关闭所有 `LnvPlatformFile`；
  - 若 `lnv_platform_destroy` 时仍有未关闭句柄，`LnvPlatform` 通过原子计数检测到后输出一条资源泄漏告警日志（与未销毁窗口/托盘一致）；但已打开的 `LnvPlatformFile` 仅持有自包含的 OS 描述符与 `LnvAllocator` 副本，在 `read`/`write`/`seek`/`size`/`close` 期间**绝不解引用已销毁的 `LnvPlatform*`**（杜绝 UAF），调用方仍可在 `lnv_context_destroy` 之前安全调用 `lnv_platform_file_close` 释放（必须在 `lnv_context_destroy` 前关闭以保证分配器零泄漏）。
- **不可信输入边界**：URI/令牌长度上限 `8192` 字节；含嵌入 NUL 或非法 UTF-8 返回 `LNV_ERR_INVALID_ARGUMENT`；iOS 仅放行系统选择器授权或合法安全作用域书签解析出的 URL，不允许任意 `file://` 越权路径。桌面平台完整实现同一组接口。
- **实现时定下来的（2026-12-30 修订，`T7-IOS-01` 第 4 批）**：
  - 打开时文件夹返回 `LNV_ERR_ACCESS_DENIED`；`TRUNCATE` 只能和 `WRITE` 一起写，并且会新建不存在的文件；写和关闭在磁盘满时返回 `LNV_ERR_NO_SPACE`。某一次写失败以后，关闭再报一次那个错。
  - **iOS 上权限在 `NSURL` 对象里，不在它的文字里**，所以选过的对象一直留到平台销毁；事件里的文字只用来找它。令牌是 `lnvb:` 加 Base64 的书签，文件改名、移动以后仍然找得到。别的文字一律 `LNV_ERR_ACCESS_DENIED`。
  - **iOS 上写的是我们自己的临时文件**，关闭时才在 `NSFileCoordinator` 里换掉用户的文件：在同一个盘上的 `NSItemReplacementDirectory` 里放好完整的新文件，再 `replaceItemAtURL:`，所以旧文件要么原样，要么整个换成新的。换不成时（没有权限、网盘或别的程序提供的文件夹不支持，错误各不相同），除了空间不够，都先留一份旧的再原地写，写失败就写回去；两条路都不成时报后一条的原因。整段放在后台任务里，切到后台也能写完。有一次写失败就不动旧文件。
  - **还在云上的文件**：别的线程上打开会等它下载；在界面线程上只启动下载，返回 `LNV_ERR_BUSY`，应用过一会儿再试。别的程序正占着文件时，界面线程最多等 1 秒，也是 `LNV_ERR_BUSY`。
  - iOS 同时只能有一个文件对话框，第二个返回 `LNV_ERR_BUSY`。`SAVE` 时系统要求先有文件，所以用户选好以后那里已经有一个空文件；`default_location` 只用最后一段当名字，没有扩展名就用第一个过滤器的。
  - **Android（2026-12-31，`T7-AND-01`）**：文件属于别的程序，打开时由它给，可能先从网上取。所以在界面线程上最多等 1 秒（写已经在那里的文件最多 9 秒），没好就返回 `LNV_ERR_BUSY`，在后台接着取，同一个调用再来一次就拿到；别的线程直接等。写用 `"wt"`，不用 `"w"`（那样长的换成短的会留下旧的尾巴）。给的不是文件而是管道时，先拷进一个已经删掉的临时文件，所以可以跳着读。写是直接写进去的，写到一半失败，旧文件就没有了：系统没有给别的办法。令牌就是那个 URI，同时向系统要长期权限，要不到返回 `LNV_ERR_ACCESS_DENIED`。同时只能有一个文件对话框，第二个返回 `LNV_ERR_BUSY`；`FOLDER` 返回 `LNV_ERR_UNSUPPORTED`。

---

## 8. 触控目标、拖拽归属、多点触控手势、刷新率与系统能力

### 8.1 触控目标 ≥ 48 dp 精确命中规则与默认密度（OQ-3 定案）

- **命中测试三步规则（`src/ui/ui_events.c`，对 `LNV_POINTER_TOUCH` 生效）**：
  1. **可见边框直接命中优先**：先按标准规则（zIndex、逆文档序、变换逆矩阵、裁剪与 `hitTestVisible`）检测触点是否落在任意可交互控件的**可见边框矩形**内；若命中，直接返回该控件（邻近控件的外扩热区**绝不抢占**已直接点中的控件）。
  2. **外扩热区按到控件边的最短距离胜出**：**仅当没有任何可交互控件的可见边框包含触点时**，才考察将可交互控件（`Button`、`CheckBox`、`RadioButton`、`Switch`、`Slider` 滑块、`TabView` 标签、`SpinBox` 步进钮、`TreeView` 展开箭头、`Toast` 关闭钮等）绕中心外扩至**至少 `48 × 48 dp`** 后的热区；多个外扩热区同时包含触点时，选取触点到控件可见边框**边（edge）的欧氏距离最短者**（严禁按中心距离胜出；距离相等时按最高 zIndex / 逆文档序最前者决胜）。
  3. **裁剪与模态隔离**：外扩热区**严格受全部祖先裁剪矩形约束**（不越出 `ScrollView` 视口或 `clip == true` 容器），且**绝不能穿透模态层/遮罩**（存在 `LNV_POPUP_MODAL` 时，仅模态弹出层子树参与直接命中与外扩命中）。
- **默认主题密度**：`LnvApp` 在 Android / iOS 上创建默认内置主题时采用 **`LNV_DENSITY_COMFORTABLE`**；桌面平台保持 `LNV_DENSITY_REGULAR` 与既有外观完全不变。

实现时定（2026-12-26，`T7-TOUCH-01`，`src/ui/ui_touch.c`）：

- **"可交互控件"**是：自己处理输入的内置控件和自定义类；订阅了 `onPointerDown`、`onClick`、`onDoubleClick` 或 `onLongPress` 的任何节点（只能拖走的卡片不算，不然卡片里的小按钮就没有热区了）。`ScrollView`、`ProgressBar`、`Dialog` 本身不算；`SplitView`、`DockSpace`、`TabView` 只算分隔条和标签条，它们的内容照样往里找。
- **热区只在需要的方向上外扩**：60 × 30 的按钮是 60 × 48，不向左右抢。控件自己或者外层有 `transform` 时，大小和距离都按屏幕上看到的算。
- **找到之后，把这根手指整个平移到控件边上**：控件收到的 `position` 在它的边框里，后面的移动带着同样的平移量。应用看 `event->input` 也是平移过的坐标。
- **手指按在停用的控件上，就是想按它**：不会改按旁边的控件。
- **一个控件里面的小部件不另外外扩**（`SpinBox` 的步进钮、`Toast` 的关闭钮、列表行里的按钮）：触点已经在外层控件的可见边框里了，按第 1 步直接命中。只有 `TreeView` 的展开箭头例外，它在自己那一行里左右各加宽 14 DIP，共 48。
- **按下、松开之间没有移动超过 8 DIP 就是点击**，松手的位置已经滑出这个小控件也算，控件自己在这期间移动了也算（点按钮拿走了焦点，软键盘收起，整个界面落回原处）。
- **手指抬起或者被系统收走之后，下面的控件不再是悬停状态**。


### 8.2 触摸拖拽归属与嵌套滚动规则

当 `LNV_POINTER_TOUCH` 触点自按下位置移动超过 **8 dp 触摸 slop** 时，按以下 5 条确定性规则决定拖拽归属：

1. **主轴锁定**：按初始超越 slop 时的主位移方向锁定拖拽轴（`|dx| >= |dy|` 锁为水平轴，否则锁为垂直轴）。
2. **自内向外首个接收者胜出**：自最初按下的叶子节点沿祖先链向上遍历，**第一个声明接受该锁定轴拖拽的节点胜出**并接管指针（向原按下子控件派发 `LNV_UI_EVENT_POINTER_CANCEL` 取消按压态）。`Slider`、`SplitView` 分隔条与 `TabView`/`DockSpace` 标签拖拽在自身工作轴上接受拖拽，因此自动优先于外层 `ScrollView` / `ListView`。
3. **嵌套滚动**：内层滚动容器优先接管；**仅当内层滚动容器在当前拖拽方向已处于边界，且这是一次新的触摸拖拽手势时**，才由外层滚动容器接管（同一手势中途滚到内层边界时不跳滚外层，抬手再拖才滚外层）。
4. **`TextArea` 滚动与选区区分**：在 `TextArea` 内，普通单指拖拽超过 8 dp 触发滚动；**长按之后继续拖拽**（或拖动选择拖柄）触发文本选区调整。
5. **第二指落下的让渡条件**：单指触摸滚动进行中若第二指落下，**仅当当前节点或其祖先链中存在接受 `LNV_UI_EVENT_PINCH` 或 `LNV_UI_EVENT_ROTATE` 的节点时**，单指滚动才让渡给双指 Pinch/Rotate 手势；若无任何节点接受 Pinch/Rotate，第二指不打断当前滚动。

实现时定（2026-12-26，`T7-TOUCH-01`）。鼠标和笔的行为完全不变，笔不滚动、没有惯性。

- **按下先等着**。触点外面有能滚动的容器（内容比视口大），或者按在 `TextArea` 上时，控件的按下态马上显示，但焦点、`onPointerDown` 和控件自己的反应要等到知道这根手指要做什么：
  - 松手前没有移动：按下、松开、点击一起发，位置都是按下的位置；
  - 停住 500 ms：先发按下，再问 `onDragPrepare`，再发 `onLongPress`；
  - 移动超过 8 DIP 而被用来滚动：控件不会收到按下。

  不等的话，每次滚动都会误操作：列表选行、`ComboBox` 弹出、`SpinBox` 加减、`Slider` 跳值、`PropertyGrid` 改值本来都在按下时做，焦点还会弹出软键盘。
- **例外**：触点和最内层容器之间有应用自己的 `onPointerDown`，或者有自定义类的 `event` 时，照旧马上发（画布要从按下的那一点开始画）。这时滚动开始会给它 `onPointerCancel`。要留住这次拖动，捕获指针（`lnv_node_capture_pointer`），或者在 `onDragStart` 里设 `handled = true`。
- **`onDragStart` 先发**，从触点往外发到将要滚动的容器为止；设了 `handled` 就归应用，否则容器开始滚动，并发 `onDragEnd`。都不接受这次拖动时照旧发 `onDragStart`、`onDragMove`、`onDragEnd`。
- **内层在这个方向已经到头、外层也没有余地时**，内层被拉出边界（§8.3）；外层还有余地就是外层滚。
- **内容比视口小的容器当它不存在**；`scrollX` / `scrollY` 为 `none` 的方向不接受拖动。
- **一个容器同时只由一根手指拖**。第二根按在同一个容器里的手指不滚动、也不点击；按在别处照常。
- **滚动时按下**：内容停在原地。松手前没有移动就什么也不发生，不是点击；移动就从那里接着滚。
- **长按之后**：应用或控件处理了长按（拖放、`onLongPress`、文字选区）就不再滚动，否则移动照样滚动。拖放开始之后，别的手指影响不到它，正在滚动的手指也不再滚动：这时只有拖放在边上滚动。
- **文字**：`TextArea` 里拖动是滚动，长按选中一个词，继续拖动按词扩展；内容不够滚动时也一样。`TextField` 沿文字方向拖动是选择，垂直方向归外层；`RichText` 拖动归外层，长按之后是选择。长按选词之后仍然发 `onLongPress`，应用可以弹出菜单。
- **软键盘**：手指滚动之后，§5.4 不再把有焦点的控件拉回来，直到光标移动、换了焦点或者键盘高度变化。

各控件对触摸拖动的反应：

| 控件 | 以前 | 现在 |
|---|---|---|
| `ScrollView` | 没有反应，只能拖滚动条 | 滚动、惯性、越界回弹 |
| `ListView`（含网格、横向）、`TreeView`、`TableView` | 按下就选中那一行，不滚动 | 滚动；轻点才选中；`TableView` 两个方向都可以 |
| `TableView` 表头 | 横向：改列宽、换列的次序 | 横向不变，纵向滚动 |
| `PropertyGrid` | 按下就改值 | 滚动；轻点才改值；名字和值之间的分隔线横向可拖 |
| `TextArea` | 选择文字 | 滚动；长按之后选择 |
| `TextField` | 选择文字 | 沿文字方向不变，垂直方向归外层 |
| `RichText` | 选择文字 | 外面有滚动容器时归外层，长按之后选择；没有时不变 |
| `Menu`（比窗口高时） | 不滚动，松手的那一项被选中 | 滚动；轻点才选中 |
| `ComboBox` 弹出的列表 | 按下就选中 | 滚动；轻点才选中 |
| `Slider` | 按下就跳过去，然后跟着手指 | 沿自己的方向不变；在滚动容器里要等手指移动或松开才跳，垂直方向归外层 |
| `SplitView`、`DockSpace` 的分隔条 | 跟着手指 | 沿自己的方向不变，另一个方向归外层；热区加宽 |
| `ColorPicker` | 跟着手指 | 色板两个方向都不变；色条横向不变，纵向归外层 |
| `TabView`、`DockSpace` 的标签 | 按下就切换 | 在滚动容器里松手才切换；标签条不能用手指滚动 |
| `Button`、`CheckBox`、`SpinBox`、`Calendar` 等 | 按下、松开 | 在滚动容器里轻点才起作用，拖动归外层 |
| 滚动条 | 拖动滑块 | 不变 |
| `CommandPalette` | 自己滚动，没有惯性 | 不变 |

### 8.3 多点触控手势（UI 识别器 + `LNV_UI_EVENT_*`）与触控惯性滚动（`T7-TOUCH-01`）

- **UI 事件类型与参数结构（`include/lunivect/ui.h`，追加于 `LNV_UI_EVENT_POPUP_CLOSED = 24u` 之后）**：
  ```c
  /* include/lunivect/ui.h (core built-in UI events 1..255; @stability experimental) */
  /* Renumbered by RFC-0040 (2026-12-24): 25 and 26 went to key chords. */
  #define LNV_UI_EVENT_PINCH  27u /* tunnel/bubble; args = const LnvPinchEventArgs * */
  #define LNV_UI_EVENT_ROTATE 28u /* tunnel/bubble; args = const LnvRotateEventArgs * */
  #define LNV_UI_EVENT_SWIPE  29u /* tunnel/bubble; args = const LnvSwipeEventArgs * */

  typedef struct LnvPinchEventArgs {
      LnvGesturePhase phase;
      uint32_t        finger_count;
      LnvVec2         center;       /* centroid in `current` node local DIP */
      float           scale;        /* multiplicative delta since previous UPDATE (1.0 at BEGIN) */
      float           total_scale;  /* cumulative scale since BEGIN */
  } LnvPinchEventArgs;

  typedef struct LnvRotateEventArgs {
      LnvGesturePhase phase;
      uint32_t        finger_count;
      LnvVec2         center;       /* centroid in `current` node local DIP */
      float           rotation_rad; /* angular delta in radians, CCW positive */
      float           total_rad;    /* cumulative angle since BEGIN */
  } LnvRotateEventArgs;

  typedef struct LnvSwipeEventArgs {
      LnvSwipeDirection direction;
      uint32_t          finger_count;
      LnvVec2           center;     /* release centroid in `current` node local DIP */
      LnvVec2           velocity;   /* DIP/s */
  } LnvSwipeEventArgs;
  ```
- **手势识别器职责划界**：
  - 多点触控手势识别器位于 **`Lunivect::UI`（`src/ui/ui_touch.c`）**（纯状态机、稳态零堆分配、可由合成多点 `LNV_EVENT_POINTER_*` 在全平台单测），消费触摸 `LNV_EVENT_POINTER_*` 并在控件树上派发 `LNV_UI_EVENT_PINCH` / `ROTATE` / `SWIPE`；
  - `LNV_EVENT_GESTURE_PINCH` / `ROTATE` / `SWIPE`（`core/event.h`）**仅用于桌面操作系统原生上报的精密触控板手势**（macOS / Windows / Wayland），移动端触摸后端不发该事件；`LnvUi` 将收到的桌面 `LNV_EVENT_GESTURE_*` 统一翻译为相同的 `LNV_UI_EVENT_PINCH` / `ROTATE` / `SWIPE` 路由至控件树，使业务控件（如 `Viewport3D`、`Canvas`）只需监听一套 UI 事件。
  - **识别阈值**：
    - Pinch：2 活跃触点间距比 `d_t / d_{t-1}` 跨越 `> 4 dp` 或 `|scale - 1| > 0.03` 进入 `BEGIN` → `UPDATE` → `END`/`CANCEL`；
    - Rotate：2 活跃触点连线角增量 `Δθ` 跨越 `> 0.05 rad` 进入 `BEGIN` → `UPDATE` → `END`/`CANCEL`（可与 Pinch 并发）；
    - Swipe：单指快速滑动（总位移 ≥ 36 dp、释放速度 ≥ 320 dp/s、主轴占比 ≥ 75%、持续 ≤ 350 ms）在 `POINTER_UP` 派发单次 `LNV_UI_EVENT_SWIPE`。
- **`ScrollView` 与 `ListView` 触控惯性滑行**：
  - 释放时以最近 `100 ms` 滑动窗口估计初速（上限 `6000 dp/s`），指数衰减 `v(t) = v0 * exp(-k * t)`（`k = 3.2 s⁻¹`）滑行至 `|v| < 12 dp/s`；抵达边界施加弹性阻尼并在松手后弹簧回弹；
  - 遵守 `reduced_motion`（开启时禁用越界回弹、缩短滑行衰减）；稳态全程零堆分配。

实现时定（2026-12-26，`T7-TOUCH-01`）：

- **适用的控件**：`ScrollView`、`ListView`、`TreeView`、`TableView`、`PropertyGrid`、`TextArea`、`Menu`，包括用它们做成的（`ComboBox`、`FontPicker` 等）。以后接到 `ui_scroll.c` 上的控件自动就有。`smoothScroll = false` 只管鼠标滚轮，不关掉惯性。
- **速度**只看事件的时间戳，不读系统时钟：最近 8 个位置，间隔不到 14 ms 的合并；窗口是松手前的 100 ms，所以停住再松手就不滑行。时间相同、倒退或者差得离谱时速度算 0，不会出现 NaN。
- **滑行**用闭式 `v0 / k * (1 - exp(-k * t))`，与帧率无关，每帧落在整像素上。只属于这一个容器，滑到头不会交给外层。滚轮、滚动函数、写 `scrollOffset`、滚动条、键盘都会马上接管。
- **越界**：手指多走 `x`，内容只走 `(1 - 1 / (0.55 * x / d + 1)) * d`，`d` 是视口在这个方向的大小，所以永远拉不出一整屏。松手或滑行撞到边界之后，用滚轮那根临界阻尼弹簧（响应 0.18 s）回来。`scrollOffset` 一直是合法值，越界只影响画在哪里，不发 `onScroll`。
- **`reduced_motion`**：没有越界；衰减快 4 倍，滑行距离是平时的四分之一。
- **静止时不请求新帧**，手指按着不动也一样。
- **捏合、旋转**的目标是两个触点的最近公共祖先；它或它外面有人订阅时，第二根手指一落下滚动就停住。自定义类不用订阅：它的 `event` 会收到 `BEGIN`，返回 `true` 就是要接管这两根手指。一批事件处理完才算一次，两指平移不会误判成缩放。`BEGIN` 时 `scale = 1`、`rotation_rad = 0`，从过了阈值的地方算起，画面不会跳。手势开始后控件会收到 `onPointerCancel`。抬起一根发 `END`，剩下的那根不再滚动，直到有另一根落下。节点中途被删，它的外层仍然会收到 `END` 或 `CANCEL`。
- **三根以上的手指**：手势只看先落下的两根。
- **轻扫**：这次按下没有被滚动、滑块、拖放、文字选区或 `onDragStart` 用掉，按着的时候没有别的手指，也没有触发长按，才会有。目标是按下的节点，方向是屏幕上的方向，从右往左书写时不翻转。
- **桌面触控板**：SDL 3.4 只报告捏合，在 macOS、Wayland、X11（XInput 2.4）上；手指数固定写 2，中心是鼠标的位置，"系统取消了手势"和正常结束分不出来。**Windows 上 SDL 什么都不报告；旋转和轻扫哪个平台都没有**，`LNV_EVENT_GESTURE_ROTATE` / `SWIPE` 要由嵌入的宿主自己发。

### 8.4 高刷新率与零空转帧节拍

1.0 帧节拍**始终跟随系统/显示器刷新率**（不提供额外帧率模式枚举）：

| 平台 | 帧节拍机制 | 60 / 90 / 120 Hz 支持 | 静止零空转保证 |
|---|---|---|---|
| Android | `AChoreographer_postFrameCallback64`（API 29+；API 26–28 用 `AChoreographer_postFrameCallback`） | 画面在动时向系统要屏幕的最高档（窗口设了帧率上限时是不低于它的整除数），一秒没有新画面就放掉：API 31 起 `ANativeWindow_setFrameRateWithChangeStrategy`（只在不闪时换），API 30 `ANativeWindow_setFrameRate`，再早跟随系统。给不给由系统定：手机给 120，平板的厂商把整台机器压在 60（`KI-2275`） | 仅在 `lnv_ui_needs_frame() || frame_mode == CONTINUOUS || 动画/惯性滑行活跃` 时注册下一帧回调；静止时不调用 `postFrameCallback`，Lunivect 线程阻塞在等待唤醒处零 CPU 休眠 |
| iOS | `CADisplayLink`（主 RunLoop `NSRunLoopCommonModes`） | iOS 15+ 设 `preferredFrameRateRange = CAFrameRateRangeMake(60, 120, 120)`，窗口设了帧率上限时换成屏幕速度的整除数里不低于上限的最小一个，不低于每秒 20 次；**iPhone 120 Hz 必须在 `Info.plist` 中声明 `<key>CADisableMinimumFrameDurationOnPhone</key><true/>`**（否则系统锁定 60 Hz，见 §10） | 静止时设 `displayLink.paused = YES`，有输入或请求帧时解除暂停 |

**画布拿不到时**（2026-12-31，KI-2281，所有后端）：等一张画布花了 0.9 秒以上，或者后端说现在没有，就不再每帧去要，歇 0.5、1、2、4 秒再试；屏幕用上了哪一帧、窗口变了大小、回到前台或得到焦点，马上恢复。回到前台后第一帧要是屏幕说没用上，再画一次，最多一次（KI-2285）。

### 8.5 屏幕方向、触觉反馈、音频焦点/路由、系统字体缩放与外接输入设备

#### 8.5.1 屏幕方向与触觉反馈（`include/lunivect/platform.h`）

```c
typedef uint32_t LnvScreenOrientation;
#define LNV_ORIENTATION_UNSPECIFIED      0u
#define LNV_ORIENTATION_PORTRAIT         1u
#define LNV_ORIENTATION_LANDSCAPE        2u
#define LNV_ORIENTATION_SENSOR_PORTRAIT  3u
#define LNV_ORIENTATION_SENSOR_LANDSCAPE 4u

typedef uint32_t LnvHapticKind;
#define LNV_HAPTIC_SELECTION 0u
#define LNV_HAPTIC_LIGHT     1u
#define LNV_HAPTIC_MEDIUM    2u
#define LNV_HAPTIC_HEAVY     3u
#define LNV_HAPTIC_SUCCESS   4u
#define LNV_HAPTIC_WARNING   5u
#define LNV_HAPTIC_ERROR     6u

/**
 * Request preferred screen orientation for `window` (Android / iOS).
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (desktop), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_set_preferred_orientation(LnvPlatformWindow *window,
                                                                LnvScreenOrientation orientation);

/**
 * Trigger a lightweight tactile feedback impulse on `window` (Android Vibrator / iOS UIFeedbackGenerator).
 * @thread platform-thread
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (desktop / no haptic hardware), or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_window_trigger_haptic(LnvPlatformWindow *window,
                                                     LnvHapticKind kind);
```

#### 8.5.2 音频焦点、会话类别与路由变更（`Audio` 不依赖 `Platform`）

- **模块边界**：`Lunivect::Audio` 保持仅依赖 `Core`，**绝不依赖 `Lunivect::Platform`**；`Lunivect::App` 也不新增强制 `Audio` 依赖边。
- **平台层会话配置与事件（`include/lunivect/platform.h`）**：
  ```c
  typedef uint32_t LnvAudioSessionCategory;
  #define LNV_AUDIO_SESSION_PLAYBACK 0u /* 主媒体播放（Android AUDIOFOCUS_GAIN; iOS AVAudioSessionCategoryPlayback） */
  #define LNV_AUDIO_SESSION_AMBIENT  1u /* 与背景音乐混音（Android 不独占焦点; iOS AVAudioSessionCategoryAmbient） */
  #define LNV_AUDIO_SESSION_RECORD   2u /* 播录/语音（Android VOICE_COMMUNICATION; iOS AVAudioSessionCategoryPlayAndRecord） */

  /**
   * Configure mobile OS audio session / focus category (no-op returning LNV_OK on desktop).
   * @thread platform-thread
   * @ownership Borrows `platform`.
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_IO.
   * @stability experimental
   */
  LNV_API LnvResult lnv_platform_set_audio_session(LnvPlatform *platform,
                                                   LnvAudioSessionCategory category);
  ```
  系统来电/闹钟/焦点抢占派发 `LNV_EVENT_AUDIO_INTERRUPTION`（`BEGAN` / `ENDED` 含 `should_resume`），耳机/蓝牙断开派发 `LNV_EVENT_AUDIO_ROUTE_CHANGED`（`LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE`，对应 Android `ACTION_AUDIO_BECOMING_NOISY` 与 iOS `AVAudioSessionRouteChangeReasonOldDeviceUnavailable`）。
- **App 层默认暂停/恢复与关闭开关（`include/lunivect/app.h`）**：
  ```c
  typedef void (*LnvAppAudioSuspendFn)(void *user, bool suspend);

  /**
   * Register an optional audio pause/resume hook with `app` (decoupled from Lunivect::Audio).
   * By default, `LnvApp` invokes `fn(user, true)` on `LNV_EVENT_AUDIO_INTERRUPTION` (BEGAN) and
   * `LNV_EVENT_AUDIO_ROUTE_CHANGED` (OLD_DEVICE_UNAVAILABLE), and invokes `fn(user, false)` on
   * `LNV_EVENT_AUDIO_INTERRUPTION` (ENDED with `should_resume == true`, only if paused by App).
   * Disable default behavior by setting `LNV_APP_PREFS_NO_AUTO_AUDIO_INTERRUPT` in `LnvAppDesc::prefs_flags`
   * or returning `true` from `LnvAppCallbacks::event`.
   * @thread app-thread
   * @ownership Borrows `app` and `user` until cleared (`fn == NULL`) or `app` is destroyed.
   * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
   * @stability experimental
   */
  LNV_API LnvResult lnv_app_set_audio_suspend_hook(LnvApp *app, LnvAppAudioSuspendFn fn, void *user);
  ```
- **2026-12-30 修订（`T7-IOS-01` 第 5 批写代码时定的，iOS）**：
  1. **打断由声音引擎自己处理，应用不用写代码。** 引擎在 iOS 上自己听 `AVAudioSession` 的通知（`src/audio/session_ios.m`），`LnvAudioOutput` 停在原处，系统说继续时接着放，拔耳机不自动继续；应用从 `on_event` 知道：`DEVICE_DISCONNECTED` 是停了，`DEVICE_SWITCHED` 的 `value` 是新的常量 `LNV_AUDIO_SWITCHED_GOES_ON` 时是又放了，`LNV_AUDIO_SWITCHED_ONLY` 时（没有说继续，或者只是换了设备）停着的照旧停着。上面的钩子留给不用 `LnvAudioOutput` 的程序，和让按钮跟着变。平台层另外听一遍，只为发事件。两个模块之间照旧没有依赖。
  2. **一件事只走一条路**：打断和拔耳机只有 `LNV_EVENT_AUDIO_INTERRUPTION`、`LNV_EVENT_AUDIO_ROUTE_CHANGED`；`LNV_EVENT_MEDIA_CONTROL` 只在用户按了锁屏、控制中心、耳机上的按钮时来（RFC-0031 §3）。
  3. **设备用时才开**：打开输出不启动设备，第一次放才启动；没有东西放 3 秒以后停下。不然一个开着的输出会一直占着声音，也耗电。只在 iOS 上这样，桌面照旧一打开就跑。
  4. **到后台**：`Info.plist` 没有 `UIBackgroundModes: audio` 时当场停设备，回前台自动接着放；有就不停，能不能出声由系统按类别定（`AMBIENT` 不能）。
  5. **`lnv_app_set_timer`（新的公共接口）**：后台没有帧，照看播放器、换下一首要有人叫。每个 App 一个，间隔 1 毫秒到一年，错过的不补。桌面上窗口最小化时一样有用。
  6. **会话的类别由应用定**，没有定过时 `LnvMediaControlsDesc.enable_bg_audio` 当作 `PLAYBACK`。
  7. **Android 照上面六条做（2026-12-31，`T7-AND-01`）**，规则是同一份 C（`audio_session.c`），下面只写不同的：
     - 第一次放声音时请求 `AUDIOFOCUS_GAIN`，没有东西放 3 秒以后停设备；焦点留到最后一个输出关掉。
     - **三种失去分开**：短暂失去（来电、闹钟、导航）停在原处，系统还回来时接着放；**永久失去**（别的播放器开始放）停下，不再自己接着放，用户再按播放时重新请求；**可以压低**的由系统压（API 26 起），我们不停也不再压一遍，应用不会听说。
     - 拔耳机（`ACTION_AUDIO_BECOMING_NOISY`）停下，不自动继续。
     - 到后台：清单里没有 `mediaPlayback` 类型的服务时停设备，回前台接着放；有就不停。
     - `AMBIENT` 不请求焦点，别人放声音也不停它。正在放的时候换用途当场生效：换成 `AMBIENT` 就还掉焦点，换回来马上去要，要不到按被拿走处理；别人正拿着焦点时，等他们还了再说。`RECORD` 和 `PLAYBACK` 一样请求焦点，录音本身还没有（`Audio` 没有录音）。
     - **Java 从 Core 拿**：`lunivect/core/android.h` 的 `lnv_android_set_java(vm, activity)`。用 Platform 的程序不用管，建平台时自动说；只用 Audio 的程序自己说一次，没说就照放，只是不请求焦点。`Audio` 因此不依赖 `Platform`。

#### 8.5.3 系统字体缩放（扩展 `RFC-0026` `LnvSystemPrefs`）

- 在 `RFC-0026` §6.1 `LnvSystemPrefsFlags` 中追加 `#define LNV_SYS_PREF_FONT_SCALE_KNOWN 0x10u`（原来写的 `0x8u` 后来给了 `REDUCED_TRANSPARENCY`），在 `LnvSystemPrefs` 尾部追加 `float font_scale;`（默认 `1.0f`，夹紧至 `[0.5f, 3.0f]`；Android 读取 `Configuration.fontScale`，iOS 读取 `UIFontMetrics` Dynamic Type 相对默认正文字号倍率；变化时派发 `LNV_EVENT_SYSTEM_PREFS_CHANGED`）。
- 在 `include/lunivect/ui.h` 新增 `LNV_API LnvResult lnv_ui_set_font_scale(LnvUi *ui, float scale);`（夹紧至 `[0.5f, 3.0f]`，在样式解析时统一缩放有效 `fontSize`，内置与自定义主题均生效）。属性本身的值不变，读回来还是原来写的；换倍率不发 `PROPERTY_CHANGED`。写死的 `height` 不跟着变。
- `LnvApp` 在启动与收到 `LNV_EVENT_SYSTEM_PREFS_CHANGED` 时**默认将 `prefs.font_scale` 应用于 UI/主题字体缩放**；应用可在 `LnvAppDesc::prefs_flags`（扩展 `RFC-0026` §6.2 `LnvAppPrefsFlags`）中关闭：
  ```c
  #define LNV_APP_PREFS_NO_AUTO_FONT_SCALE      0x10u /* 关闭自动跟随系统字体缩放 */
  #define LNV_APP_PREFS_NO_AUTO_AUDIO_INTERRUPT 0x20u /* 关闭 App 默认音频中断/拔耳机暂停恢复 */
  ```

#### 8.5.4 外接硬件键盘、鼠标与触控笔

- Android（USB/蓝牙键盘、鼠标、触控板、S-Pen 等手写笔）与 iOS / iPadOS（Magic Keyboard、蓝牙鼠标、Apple Pencil）的外接输入**全部直接路由至既有 Lunivect 事件**，不引入移动端并行事件：
  - 外接键盘 → `LNV_EVENT_KEY_DOWN` / `LNV_EVENT_KEY_UP` / `LNV_EVENT_TEXT_INPUT`（含标准 `LnvKeyMods` 修饰键）；
  - 外接鼠标/触控板 → `LNV_EVENT_POINTER_*`（`pointer_type == LNV_POINTER_MOUSE`）与 `LNV_EVENT_POINTER_WHEEL`；
  - 触控笔 / Apple Pencil → `LNV_EVENT_POINTER_*`（`pointer_type == LNV_POINTER_PEN`，填入归一化压感 `pressure`）。
- **iPadOS 的细节（2026-12-30 修订）**：没有按下时的移动只有手势识别器知道。悬停的鼠标是 1 号指针，悬停的 Pencil 是 17 号，离开时发 `LNV_EVENT_WINDOW_POINTER_LEAVE`。滚轮一格是一格；触控板是像素，松手后的滑行由我们续（每毫秒乘 0.998，和 `UIScrollView` 一样），再碰一下就停。触控板的捏合和旋转发 `GESTURE_PINCH`、`GESTURE_ROTATE`（逆时针为正）。应用的 `Info.plist` 要写 `UIApplicationSupportsIndirectInputEvents`，否则系统把鼠标变成手指。

---

## 9. 既有 `platform.h` 全部函数移动端行为表

iOS 一列已经照这张表做完（2026-12-30，`T7-IOS-01` 第 4、5 批）。和表里写的有关、要多说一句的：

- **剪贴板**：iOS 在程序读别的应用复制的内容时会问用户“允许粘贴吗”。所以只有应用要内容时才读；`has_format`、`list_formats` 和文字框菜单里“粘贴”亮不亮只看类型，不会问。`lnv_platform_clipboard_read_async` 在另一个线程读，用户想多久都不卡界面。回到前台时比 `changeCount`，变了才发 `LNV_EVENT_CLIPBOARD_CHANGED`。写 `image/bmp` 时同时放一份 PNG，读 `image/bmp` 时别的格式会转过来。
- **锁定方向**：`Info.plist` 不允许的方向返回 `LNV_ERR_UNSUPPORTED`（交给 UIKit 会崩）。iOS 16 起用 `requestGeometryUpdate`，15 用旧办法。`LANDSCAPE` 是两个横向里的一个，已经横着就不翻。
- **触觉**：iPhone 有，iPad 返回 `LNV_ERR_UNSUPPORTED`，`caps_ex.haptics` 说的就是这个。
- **`open_url`**：打不开（没有邮件程序）时系统过后才说，只写一条日志。
- **Android 一列**也照这张表做完了（2026-12-31，`T7-AND-01`），由 `org.lunivect.platform.LnvSystem` 做；没有这个类的程序，这些函数返回 `LNV_ERR_UNSUPPORTED`。写图片到剪贴板要清单里有 `LnvClipProvider`（AAR 带着）。
- **`window_raise`**：两边都是 `LNV_ERR_UNSUPPORTED`：程序不能自己到前面来，到了前面窗口就占满屏幕。
- **`set_keep_awake`**：两边都只有 `DISPLAY`；`SYSTEM` 返回 `LNV_ERR_UNSUPPORTED`。

下表穷举 `include/lunivect/platform.h`（含 `RFC-0026` 已定案桌面集成函数）在 Android 与 iOS 上的确定性行为（`正常` = 按契约工作；`空操作 LNV_OK` = 无副作用返回 `LNV_OK`；`UNSUPPORTED` = 返回 `LNV_ERR_UNSUPPORTED`）：

| `platform.h` 函数组 | Android | iOS | 备注 |
|---|---|---|---|
| `lnv_platform_create` / `destroy` / `caps` / `caps_ex` | 正常 | 正常 | `caps_ex.multi_window = false`、`window_insets = true` |
| `poll_event` / `wait_event` / `wake` / `push_event` | 正常 | 正常 | `poll_event` / `wait_event` 返回 `bool` |
| `set_live_resize_callback` | 空操作 `LNV_OK` | 空操作 `LNV_OK` | 移动端无桌面模态拖拽循环，回调永不触发 |
| `window_create`（第 1 窗 / 第 2 窗） | 第 1 窗正常 / 第 2 窗 `UNSUPPORTED` | 第 1 窗正常 / 第 2 窗 `UNSUPPORTED` | 单原生窗口绑定 Activity / UIWindow |
| `window_destroy` / `id` / `from_id` / `size` / `pixel_size` / `content_scale` / `display_id` | 正常 | 正常 | 反映当前 Activity / UIWindow 与主屏指标 |
| `window_native_surface` | 正常（无表面期 `LNV_ERR_BUSY`） | 正常（无表面期 `LNV_ERR_BUSY`） | Android `ANativeWindow*`；iOS `UIView*` + `CAMetalLayer*` |
| `window_set_title` | 空操作 `LNV_OK` | 空操作 `LNV_OK` | Android 可选更新最近任务栏描述 |
| `window_set_size` / `set_min_size` / `set_max_size` | `UNSUPPORTED` | `UNSUPPORTED` | 窗口尺寸由 OS 控制；分屏/旋转通过 `WINDOW_RESIZED` 上报 |
| `window_get_position` / `set_position` / `client_to_desktop` / `desktop_to_client` | `UNSUPPORTED` | `UNSUPPORTED` | `caps_ex.window_position = false` |
| `window_show` / `window_hide` | `show` 空操作 `LNV_OK` / `hide` `UNSUPPORTED` | `show` 空操作 `LNV_OK` / `hide` `UNSUPPORTED` | 移动端主窗口已由 OS 可见，忽略 `show` 保障桌面代码直迁；不可程序隐藏 |
| `window_minimize` | 正常（`moveTaskToBack(true)`，`LNV_OK`） | `UNSUPPORTED` | iOS HIG 禁止应用主动退后台 |
| `window_maximize` / `window_restore` / `window_is_maximized` | `maximize` `UNSUPPORTED` / `restore` 空操作 `LNV_OK` / `is_maximized` 返回 `false` | `maximize` `UNSUPPORTED` / `restore` 空操作 `LNV_OK` / `is_maximized` 返回 `false` | 移动端主窗口已处于正常显示态，`restore` 空操作返回 `LNV_OK` 保障桌面代码兼容 |
| `window_set_fullscreen` | 正常（沉浸式隐藏/显示系统栏，`LNV_OK`） | 正常（隐藏/显示状态栏与 Home 指示条，`LNV_OK`） | 通过 `WindowInsetsControllerCompat` / `UIViewController` 控制 |
| `window_set_background` | 正常 | 正常 | 窗口还没画、转屏时看见的底色；状态栏的字也跟着它选深浅 |
| `window_raise` | `UNSUPPORTED` | `UNSUPPORTED` | 见上 |
| `set_keep_awake`（`DISPLAY` / `SYSTEM`） | 正常 / `UNSUPPORTED` | 正常 / `UNSUPPORTED` | 见上 |
| `set_audio_session` | 正常 | 正常 | §8.5.2 |
| `window_set_icon` / `set_always_on_top` / `set_parent` / `set_modal` / `set_hit_test` / `set_a11y_get_object` | `UNSUPPORTED`（`is_always_on_top` 返回 `false`） | `UNSUPPORTED`（`is_always_on_top` 返回 `false`） | 桌面多窗/自绘标题栏/Win32 UIA 专用 |
| `window_set_cursor` | 空操作 `LNV_OK`（外接鼠标时可选映射 `PointerIcon`） | 空操作 `LNV_OK` | `LnvPlatformCaps::cursors = false` |
| `window_set_text_input` / `window_set_text_input_ex` | 正常（`GameTextInput`） | 正常（`UITextInput`） | 见 §5 镜像同步协议 |
| `clipboard_set_text` / `get_text` 及 `set_data`/`get_data`（`text/plain`） | 正常（`ClipboardManager`） | 正常（`UIPasteboard`） | UTF-8 纯文本 |
| `clipboard_set_data` / `get_data`（`text/html`） | 正常（`ClipData.newHtmlText`） | 正常（`public.html`） | HTML 片段互通 |
| `clipboard_set_data` / `get_data`（`image/*`）及 `set/get_image_rgba8` | 正常（读：经 `ContentResolver` 直接打开 `content://` 图片 URI，零应用配置；写：由 AAR 内置 `${applicationId}` 前缀 `ContentProvider` 经 manifest merger 自动合并提供，仅未用 AAR 且未声明该 provider 时返回 `UNSUPPORTED`） | 正常（`public.png` / `image/bmp` 桥接） | Android 1.0 完整支持图片剪贴板读写 |
| `clipboard_has_format` / `list_formats` / `clear` | 正常（覆盖上述受支持类型；未支持自定义二进制 MIME 写返回 `UNSUPPORTED`） | 正常 | — |
| `show_file_dialog`（`OPEN` / `SAVE`） | 正常（SAF，带 `OPAQUE_URI` 标志） | 正常（`UIDocumentPickerViewController`，带 `OPAQUE_URI` 标志） | 配合 `lnv_platform_file_*` 读写（§7） |
| `show_file_dialog`（`FOLDER`） | **`UNSUPPORTED`（1.0）** | **`UNSUPPORTED`（1.0）** | 1.0 不支持移动端目录选择器 |
| `display_count` / `display_info` / `display_info_ex` | 正常 | 正常 | `usable_bounds` 扣除安全区，`refresh_rate` 上报 60/90/120 Hz |
| `system_theme` / `system_prefs` / `preferred_locales` / `default_text_direction` | 正常 | 正常 | `system_prefs` 含 `font_scale` 与 `reduced_motion` / `high_contrast` / `reduced_transparency` |
| `open_url` | 正常（`ACTION_VIEW` Intent） | 正常（`UIApplication.openURL`） | 仅放行 `http`/`https`/`mailto` |
| `raw_input_*`（`caps`/`enable`/`disable`/`drain`/`stats`/`inject`） | `caps` 返回 `NONE`；`enable`/`drain`/`inject` 返回 `UNSUPPORTED`；`disable` 空操作 | 同 Android | 桌面高精度原始键盘通道专用 |
| `start_drag` / `cancel_drag` / `tray_*` / `set_app_menu` / `app_menu_*` | `UNSUPPORTED`（`tray_id`/`app_menu_epoch` 返回 `0u`） | `UNSUPPORTED`（`tray_id`/`app_menu_epoch` 返回 `0u`） | 桌面专属 `RFC-0026` 能力 |

---

## 10. Android 与 iOS 专属细节、分发与 16 KB 页对齐门禁

### 10.1 Android：AGDK 源码、Manifest `configChanges`、字体/断行、ABI 与 16 KB 门禁

1. **AGDK 源码入库**（遵循 `docs/architecture/14-dependencies.md`）：将 Google AGDK `games-activity` 与 `games-text-input`（Apache-2.0）锁定提交源码入库 `third_party/agdk/`，记录 SHA-256 至 `third_party/MANIFEST.json` 与 `THIRD_PARTY_NOTICES.txt`；以 **NDK r30 + `c++_static`** 编译，最低 **API 26**。
2. **`include/lunivect/platform_android.h` 最小入口绑定**（不向公共 `platform.h` 泄漏 JNI 头文件）：
   - `lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)`（见 §3.1.1）；
   - `lnv_platform_android_attach_activity(void *game_activity)`（嵌入式自定义 `GameActivity_onCreate` 绑定用，等价于 `attach_activity_ex(..., NULL)`；无回调表时软键盘、insets 与 IME 镜像返回 `LNV_ERR_UNSUPPORTED`）；
   - `lnv_platform_android_attach_activity_ex(void *game_activity, const LnvAndroidAgdkOps *ops)` 与由 `lunivect_android_entry` 静态库提供（不含 `LNV_API`、不在 `liblunivect.so` 内）的 `lnv_android_entry_default_agdk_ops(void)`（Claude 2026-12-21 确认，`@stability experimental`）；
   - `lnv_platform_android_app_data_dir(LnvPlatform *p, char *buf, size_t cap, size_t *out_len)`（返回应用私有 `internalDataPath`，用于设置/缓存，与 SAF 用户文档严格区分）。
3. **示例与模板 `AndroidManifest.xml` 强制 `configChanges`**：
   - 示例应用与模板的 `<activity>` 必须声明：
     ```xml
     android:configChanges="orientation|screenSize|smallestScreenSize|screenLayout|uiMode|density|fontScale|fontWeightAdjustment|locale|layoutDirection|colorMode|keyboard|keyboardHidden|navigation"
     ```
     确保横竖屏旋转、折叠屏形态切换、分屏尺寸变化、深浅色与色彩模式切换（`uiMode` / `colorMode`）、系统字体缩放与字重调整（`fontScale` / `fontWeightAdjustment`）以及语言与文字方向切换（`locale` / `layoutDirection`）直接派发为 `LNV_EVENT_WINDOW_RESIZED`、`LNV_EVENT_THEME_CHANGED`、`LNV_EVENT_SYSTEM_PREFS_CHANGED` 与 **`LNV_EVENT_LOCALE_CHANGED`**（`RFC-0026` §6.1，`0x104u`），**不触发 Activity 销毁重建**。
4. **GPU 后端自动回退**（配合 `ADR-0020` / `T7-GPU-01`）：Android `LNV_GPU_BACKEND_AUTO` 在 Vulkan 不可用（例如 Adreno 650 / Android 13 / Vulkan 1.1.128 缺少 `VK_KHR_dynamic_rendering`）或命中黑名单时自动切换到 GLES 3.0，并在日志记录设备名、驱动版本与回退原因。
5. **Android 系统字体发现与 SA 断行（关闭 `KI-048` 与 `KI-034` Android 部分，位于 `src/text/platform_android.c`）**：
   - **API 29+**：`dlopen("libandroid.so")` + `dlsym` 解析 `ASystemFontIterator_*`、`AFont_*`、`AFontMatcher_*`，按码点、字重、斜体与 BCP-47 locale（区分 `zh-Hans` / `zh-Hant` / `ja` / `ko`，覆盖拉丁、CJK、阿拉伯、泰文、彩色表情）定位系统字体文件供 FreeType/HarfBuzz 加载；
   - **API 26–28 回退**：有界只读解析 `/system/etc/fonts.xml`（文件上限 512 KiB，无外部 XML 依赖）构建按语言与字重索引的字体表；
   - **SA 字典断行（泰文/老挝文/高棉文/缅甸文）**：API 31+ `dlopen("libicu.so")` 解析 NDK 稳定 C API `ubrk_open` / `ubrk_setText` / `ubrk_next` / `ubrk_close`（`UBRK_LINE`）；API 26–30 退回既有 `libunibreak` 规则。
6. **ABI 范围、Prefab AAR 与 16 KB ELF 页对齐硬门禁**：
   - **支持 ABI**：Prefab AAR 与发布产物同时包含 **`arm64-v8a`**（真机）与 **`x86_64`**（模拟器）；**1.0 明确不支持 `armeabi-v7a`（32 位 ARM）**；
   - **链接选项**：Android 工具链统一为所有共享库与可执行目标追加 `-Wl,-z,max-page-size=16384`；
   - **可机检门禁**：新增 `tools/android/check_16k_alignment.py`（纯 Python 解析 ELF64 `PT_LOAD` program headers，零外部依赖，配单元测试）：
     - 同时检查 `.so`、`.aar` 与 `.apk` 中 **`arm64-v8a` 与 `x86_64` 两种 ABI** 的全部原生 `.so` 的每个 `PT_LOAD` 段满足 `p_align >= 16384` 且 `(p_align % 16384) == 0`；
     - 对 APK 内未压缩 `.so` 额外检查其在 zip 内的文件偏移满足 `offset % 16384 == 0`；
     - 接入 `.github/workflows/ci.yml` 与 `tools/release/check_release.py` 硬门禁；
   - **Prefab AAR**：`tools/android/package_aar.py` 生成标准 Prefab v2 `.aar`（`AndroidManifest.xml` 包名 `org.lunivect.sdk`、Prefab 包名 `lunivect`，未来发布 Maven 时沿用同一套坐标；不含 `<activity>` 声明）：
     - `classes.jar`：离线用 `javac`（字节码目标 ≤ Java 11）编译锁定版本 AGDK（`abacb923`）的 `com.google.androidgamesdk.GameActivity`、`com.google.androidgamesdk.gametextinput.*` 以及 `org.lunivect.platform.LnvBackHelper`；消费方使用本 AAR 时**不得**再依赖 `androidx.games:games-activity`。
     - Prefab 模块一 `lunivect`：`jni/{arm64-v8a,x86_64}/liblunivect.so`（`static: false`、`stl: "none"`）+ 公开头文件。
     - Prefab 模块二 `lunivect_android_entry`：`libs/android.{arm64-v8a,x86_64}/liblunivect_android_entry.a`（`static: true`，`stl: "c++_static"`，含 `backend_android_entry.c` 与锁定版 `lnv_agdk`），在 `LNV_ANDROID_DEFAULT_ENTRY=ON` 时导出 `GameActivity_onCreate`，在 `ON`/`OFF` 下均提供 `lnv_android_entry_default_agdk_ops()`，并经 `LnvAndroidAgdkOps` / `lnv_platform_android_entry_start` / `lnv_platform_android_attach_activity_ex`（`@stability experimental`，Claude 2026-12-21 确认）桥接 `liblunivect.so`。消费方必须使用 **`ANDROID_STL=c++_static`**，1.0 不支持 `c++_shared` 消费方。

### 10.2 iOS：UIKit / Metal / ProMotion 120 Hz / `PrivacyInfo.xcprivacy` / `XCFramework`

- **定位**：1.0 期间与 Android 共享全部上层 UI / 触控 / Insets / 手势 / 生命周期 / 文件 API；实现排在 Android 之后，CI 在 macOS runner 上执行 `ios-arm64` 交叉编译、`XCFramework` + `PrivacyInfo.xcprivacy` + `Package.swift` 校验及 iOS Simulator 单元测试；未在 iOS 真机测试前诚实标注 `implemented (untested on iOS hardware)`。
- **`include/lunivect/platform_ios.h`**：提供 `lnv_ios_main`（§3.1.2）以及嵌入式 `UIViewController` / `UIView`（`CAMetalLayer`）绑定，处理 `UITextInput` 镜像同步、`safeAreaInsets`、键盘通知、`CADisplayLink`、`UIImpactFeedbackGenerator` / `UISelectionFeedbackGenerator` / `UINotificationFeedbackGenerator`、`AVAudioSession`、前后台与 `didReceiveMemoryWarning`。
- **iPhone 120 Hz ProMotion 配置（必填）**：iOS 模板、示例应用 `Info.plist` 与集成文档必须包含：
  ```xml
  <key>CADisableMinimumFrameDurationOnPhone</key>
  <true/>
  ```
  否则 iPhone Pro 机型即使设置了 `preferredFrameRateRange = (60, 120, 120)` 也会被系统锁定在 60 Hz。
- **Metal iOS 差异**：统一内存（`MTLStorageModeShared`）；进入 `WILL_ENTER_BACKGROUND` 时必须在回调返回前完成 `lnv_gpu_wait_idle` 并禁止后台提交新 Metal 命令缓冲。
- **`PrivacyInfo.xcprivacy`**：随 `XCFramework` 打包，逐项声明 Lunivect 与第三方库实际调用的 Required Reason API（例如 `NSPrivacyAccessedAPICategoryFileTimestamp`、`NSPrivacyAccessedAPICategorySystemBootTime`、`NSPrivacyAccessedAPICategoryDiskSpace`），禁止虚报或漏报。
- **`XCFramework` 与 SwiftPM（OQ-4 定案）**：打包 `ios-arm64`（真机）+ `ios-arm64_x86_64-simulator`（模拟器）双片 `Lunivect.xcframework`（不含 Mac Catalyst）与 `Package.swift` 二进制目标清单模板，由 macOS CI 校验。
- **做成的样子（2026-12-31 修订，`tools/ios/make_package.py`）**：
  - 不是一个 `Lunivect.xcframework`，是九个，和桌面 SDK 的 `Lunivect::…` 一样分：`Lunivect`（窗口、界面、画布、文字、图片、动画、Metal）、`LunivectLayout`、`LunivectAudio`、`LunivectMedia`、`LunivectGame2D`、`Lunivect3D`、`LunivectModelImport`、`LunivectSvg`、`LunivectInspect`。每个里面是合起来的静态库、它自己的头文件和模块表。装出来的库或头文件有哪个没归到任何部分，脚本报错。
  - 每个部分在 `Package.swift` 里是两个目标：`XCFramework` 本身，和一个只有几行源码的 `…Support`。二进制目标带不了链接选项，静态库也带不了资源，所以要链接的系统框架、`libc++` 和 `PrivacyInfo.xcprivacy` 都放在 `…Support` 里。
  - 模块表放在和模块同名的文件夹里（`LunivectAudio/`……；核心的在 `lunivect/`，Mac 的盘不分大小写）。Xcode 把所有 `XCFramework` 的头文件拷进同一个文件夹，都放在根上会互相覆盖；放在别的名字的文件夹里，Xcode 26 编 Swift 时找不到（“Unable to resolve module dependency”）。区分大小写的盘上因此不能用 Swift。
  - 隐私清单由 `tools/ios/privacy.py` 和 `nm -u` 的结果对照，漏写、多写都失败。`lnv_fs_disk_space` 用到的 `statfs` 不写进我们的清单：为什么要问剩余空间，只有应用知道；没有叫它的程序里没有这个函数。
  - CI（`ios.yml` 的 `package`）：编三份、做包、每个部分 `-all_load` 链接一遍、量体积、Swift 读本地和下载两种清单、用 Xcode 编 `examples/ios-app` 的 C 和 Swift 两个程序、在模拟器里看画面不是空的。

---

## 11. 非 Windows 无障碍桥接（`T7-A11Y-01`）

三平台无障碍桥**完全复用**既有 `LnvUi` 语义树（`RFC-0017`、`LnvSemanticNode`、`LnvSemanticEvent` 增量队列、焦点/值/状态/文本选区/Live Region 通知），不新增平行语义数据结构：

| 平台 | 原生接口 | 桥接文件 | 核心映射与线程模型 | CI 自动化验证 |
|---|---|---|---|---|
| **macOS**（Tier 1） | `NSAccessibility`（`NSAccessibilityElement` 子类） | `src/app/a11y_macos.m` | 主线程同属 UI 线程；`LnvSemanticRole` → `NSAccessibilityRole`；`accessibilityChildren` / `accessibilityFrame`（Cocoa 翻转 Y）/ `accessibilityLabel` / `accessibilityValue` / `accessibilityPerformPress`；通知走 `NSAccessibilityPostNotification` | macOS CI 单元测试查询 `NSAccessibilityElement` 树、角色、边界、执行 `accessibilityPerformPress` 并验证通知 |
| **Android**（TalkBack） | `View.getAccessibilityNodeProvider()` → `AccessibilityNodeProvider` / `AccessibilityNodeInfo`（JNI） | `src/app/a11y_android.c` + Java 轻量桥 | **按 §3.1.3 不可变快照模型**：仅在系统无障碍启用时在每次 `lnv_ui_update` 后在锁外构建不可变语义快照，由极小 `LnvMutex` 仅保护指针交换与引用计数增持（读写与释放均在锁外）；`performAction`（`ACTION_CLICK`/`ACCESSIBILITY_FOCUS`/`SCROLL_*`/`SET_TEXT`）异步 `lnv_ui_post` 回 Lunivect 线程；虚拟节点 ID 用低 31 位映射表防冲突；通知走 `TYPE_VIEW_FOCUSED` / `WINDOW_CONTENT_CHANGED` / `ANNOUNCEMENT` | 宿主侧纯 C 映射、不可变快照并发读写与 ID 表单元测试（全平台 CI）+ Android arm64/x86_64 交叉编译；TalkBack 真机听读归 `TR-VAL-01` |
| **iOS**（VoiceOver） | `UIAccessibilityContainer` / `UIAccessibilityElement` | `src/app/a11y_ios.m` | 主线程即 owner 线程；映射 `accessibilityTraits`（Button / Selected / NotEnabled / Adjustable / Header / Link / StaticText）、`accessibilityLabel`、`accessibilityValue`、`accessibilityFrameInContainerSpace`；支持 `accessibilityActivate` / `accessibilityIncrement` / `accessibilityDecrement`；通知走 `UIAccessibilityPostNotification` | macOS CI iOS Simulator 单元测试查询 `UIAccessibilityElement` 属性与动作；VoiceOver 真机听读归 `TR-VAL-01`（视设备） |
| **Linux**（`AT-SPI2`） | — | **延后至 1.1** | 需 D-Bus/AT-SPI 外部守护进程，不在 1.0 引入运行时外部依赖；在 `feature-matrix.md` 与 1.0 Release Notes 显式说明 | — |

- 全部三个桥接遵循 `LNV_PLATFORM_WINDOW_NO_A11Y` 标志（置位时零初始化开销），且不触碰密码字段明文（遵循 `RFC-0023` §4.3 密码四条不变量）。

---

## 12. 开放问题审定记录（OQ-1 至 OQ-4，Claude 2026-12-20 审定）

| 编号 | 议题 | 审定结论 | 定案要点 |
|---|---|---|---|
| **OQ-1** | SAF / 安全作用域文件读写采用独立 `LnvPlatformFile` 还是扩展 `LnvFileSystem` | **方案 A + §7 三项增补** | 保持 `LnvPlatformFile` 与路径型 `LnvFileSystem` 正交；增补 `lnv_platform_file_display_name`、`lnv_platform_file_persist_uri`，1.0 移动端 `LNV_FILE_DIALOG_FOLDER` 返回 `LNV_ERR_UNSUPPORTED`；明确保存截断（Android `"wt"`）与 `lnv_platform_destroy` 期间未关闭句柄契约。 |
| **OQ-2** | 预测性返回（`LNV_BACK_PREDICTIVE_PROGRESS`）期间 `LnvUi` 的默认行为 | **方案 A + 手势归属锁定** | 在返回手势开始时刻锁定归属：若当时 `LnvUi` 有打开的弹出层/覆盖层，则**整次手势的所有阶段归 UI，应用不收到任何阶段**（`COMMIT` 时关闭最上层覆盖层）；仅当开始时刻无覆盖层时，整次手势全部交给应用（应用 `COMMIT` 返回 `false` 时 `LnvApp` 调 `moveTaskToBack` 不销毁 Activity）。 |
| **OQ-3** | 移动端 48 dp 最小触控热区的实现层与冲突裁决 | **方案 A + 边距离三步规则** | 在 `src/ui/ui_events.c` 命中测试层对 `LNV_POINTER_TOUCH` 实现三步规则：① 触点在控件可见边框内直接命中；② 仅当无控件可见边框命中时才考察外扩至 48×48 dp 的热区，按到控件可见矩形**边（edge）**的最短距离胜出（禁用中心距离）；③ 外扩热区受祖先裁剪约束且不得穿透模态层。 |
| **OQ-4** | 1.0 `XCFramework` 切片范围 | **方案 A** | 1.0 交付 `ios-arm64`（真机）+ `ios-arm64_x86_64-simulator`（模拟器）双片 `XCFramework`，暂不含 Mac Catalyst。 |

---

## 13. 测试与验收计划

1. **自动化单元测试（桌面全平台 CI + Android 真机 + iOS Simulator CI）**：
   - `android.threading_no_deadlock`：并发压测 `onNativeWindowDestroyed`（验证等待交换链销毁后才返回）与 `onStop`（含模拟慢保存 > 2 s 验证 2 秒超时放行与告警日志），同时 Lunivect 线程并发异步下发 `set_text_input_ex`、`trigger_haptic`、`set_back_intercept`，验证零死锁（遵循 §3.1.1 死锁预防规则）。
   - `platform.mobile_lifecycle`：验证 `onPause`/`willResignActive` 仅发 `WINDOW_FOCUS_LOST` 且继续渲染；`onStop`/`didEnterBackground` 发 `WILL/DID_ENTER_BACKGROUND` 并排空 GPU；`SURFACE_DESTROYED` 无表面期核对全部 API 返回值（`LNV_ERR_BUSY` / 设备资源保留 / `poll_event` `bool` / `lnv_app_poll` 非阻塞）→ `SURFACE_CREATED` 恢复；iOS `lnv_app_run` 返回 `LNV_ERR_UNSUPPORTED`；验证带桌面专属字段（min/max size、桌面窗口标志、`parent == NULL`）的 `LnvWindowDesc` 在移动端成功创建主窗口且 `window_show`/`window_restore` 返回 `LNV_OK`、`window_hide` 返回 `LNV_ERR_UNSUPPORTED`；第二窗口返回 `LNV_ERR_UNSUPPORTED`；`DockSpace` 禁止浮出且跨平台布局 JSON 往返保留原 `"floating"` 记录。
   - `platform.insets_and_ime_pan`：验证 `LNV_SAFE_AREA_AUTO`（背景全屏、内容内缩）与 `LNV_SAFE_AREA_MANUAL`，验证 `Popup`/`Dialog`/`Toast` 在两种模式下均受安全区+软键盘约束；验证 `gesture_left/right/bottom` 上报；验证基于控件上报 `caret_dip`（含自定义可编辑控件与可编辑 `ComboBox`）的自动滚到软键盘上方与收起还原。
   - `platform.soft_keyboard_mirror`：经 `host` 后端 `set_text_input_ex` 尾回调验证 4 KiB 字素簇边界截断、**连续突发 20 次携带同一 `revision` 的 `LNV_EVENT_TEXT_REPLACE` 零丢字且严格保序**（UI 原样应用时不递增 `revision`、不回发镜像）、仅分歧时递增 `revision` 丢弃旧版编辑并重同步、无组合且空闲 500 ms 才重滑窗、`RFC-0026` §2.3 会话代数过期过滤，以及密码字段按 Unicode 码点 1:1 映射 `'*'` 且明文零泄露。
   - `platform.back_routing`：验证 `lnv_app_set_has_back_stack` 与弹出层联合决定 `intercept`；验证手势开始时刻归属锁定（有覆盖层时应用不收到任何阶段；无覆盖层时全部阶段给应用；`COMMIT` 未消费调 `moveTaskToBack` 不销毁 Activity）。
   - `platform.file_uri`：验证 `LNV_FILE_DIALOG_FLAG_OPAQUE_URI`、`lnv_platform_file_open_uri`/`display_name`/`persist_uri`/`read`/`write`/`seek`/`size`/`close`、保存模式严格截断无尾部残余字节、`LNV_ERR_ACCESS_DENIED`、移动端 `FOLDER` 返回 `LNV_ERR_UNSUPPORTED`、超长 URI 拒绝、`lnv_platform_destroy` 后未关闭句柄告警且安全 `close` 及计数分配器零泄漏。
   - `platform.audio_focus_and_font_scale`：验证 `lnv_platform_set_audio_session`、`LNV_EVENT_AUDIO_INTERRUPTION` / `ROUTE_CHANGED` 与 `LnvApp` 默认暂停/恢复（及 `NO_AUTO_AUDIO_INTERRUPT` 关闭）；验证 `LnvSystemPrefs::font_scale` 自动应用至 `LnvUi`（及 `NO_AUTO_FONT_SCALE` 关闭）。
   - `ui.touch_gestures_and_inertia`：合成多点触控序列验证 `LNV_UI_EVENT_PINCH` / `ROTATE` / `SWIPE` 与桌面 `LNV_EVENT_GESTURE_*` 统一翻译；验证 §8.1 48 dp 三步命中规则（直接命中优先、边距离胜出、祖先裁剪、模态隔离）；验证 §8.2 5 条触摸拖拽归属与嵌套滚动规则；验证 §5.3 触摸长按选词、48 dp 拖柄、浮动工具栏与密码仅 Paste/Select All；验证 `ScrollView`/`ListView` 惯性滑行与回弹（稳态零分配、`reduced_motion` 遵守）。
   - `android.check_16k_alignment`：`tools/android/test_check_16k_alignment.py` 正反测试，CI 强制校验 `arm64-v8a` 与 `x86_64` 双 ABI 的 `.so` / `.aar` / `.apk`。
   - `a11y.macos` / `a11y.ios` / `a11y.android_snapshot`：覆盖三平台无障碍桥接映射、TalkBack 无障碍关闭时零快照生成与开启时不可变快照并发读取 + 动作异步回传、密码字段零泄露。
2. **Android 两台真机实测（小米 14 Pro Adreno 750 Android 16 + 小米平板 M2105K81C Adreno 650 Android 13）**：
   - 完整演示 APK（Gallery + 3D 场景）：触摸滑行、Pinch/Rotate 缩放、中文/英文软键盘镜像编辑与光标避让、长按选词复制、全面屏安全区与 `configChanges` 不重建旋转、返回手势、10 次前后台切换、`AFontMatcher` 中/日/韩/阿/泰/Emoji 字体渲染与泰文 ICU4C 断行、SAF 打开/保存（截断覆盖）/持久化令牌重开、Vulkan（手机）与 GLES 3.0（平板）双路径。
   - 两台均为 Adreno GPU，文档继续诚实标注“未在 Mali / PowerVR 上测试”。
