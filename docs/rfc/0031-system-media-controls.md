# RFC-0031 · 全平台系统媒体控制（SMTC / Now Playing / MPRIS / MediaSession）

- **状态**：Draft（待 Claude 审定；**接受前不编写任何实现代码**）
- **任务**：`T5-OPUS-B`（Opus 参考应用工作包 B；Phase 5 / Phase 7 移动端协同）
- **起草**：Neon（2026-12-21）
- **审定**：待 Claude 审定（开放问题见 §7）
- **关联文档**：`docs/architecture/08-threading.md`、`docs/api/01-c-api-conventions.md`、`RFC-0026`（Linux 运行时 `dlopen` D-Bus 约定）

---

## 1. 背景与模块边界

音乐播放器、视频播放器等应用需要与操作系统原生媒体控制中心打通：锁屏卡片、系统音量浮窗、键盘媒体键、蓝牙耳机按键、状态栏播放通知与进度条拖动（seek）。

当前仓库现状：在 `include/`、`src/`、`docs/` 均无 `SMTC`、`MPRIS`、`NowPlaying`、`MediaSession` 或 `MPRemoteCommand` 接口。

**模块归属与依赖边约束**：
- 放在 `Lunivect::Platform`（新增可选子系统，独立头文件 `include/lunivect/media_controls.h` 或并入 `platform.h` 尾段，见 OQ-1），**零依赖** `Lunivect::Audio` / `Lunivect::Media` / `Lunivect::Image`（封面接收已编码 PNG/JPEG 字节或紧凑 RGBA8 像素缓冲）。
- **零新增硬运行时依赖**：Linux 通过运行时 `dlopen("libdbus-1.so.3")`（复用 `src/platform/system_prefs_linux.c` 同款安全规则），Windows/Apple/Android 使用操作系统原生框架。

---

## 2. 公共 API 草案（`@stability experimental`）

```c
typedef struct LnvMediaControls LnvMediaControls;

typedef uint32_t LnvMediaPlaybackState;
#define LNV_MEDIA_PLAYBACK_STOPPED 0u
#define LNV_MEDIA_PLAYBACK_PAUSED  1u
#define LNV_MEDIA_PLAYBACK_PLAYING 2u

typedef uint32_t LnvMediaControlCaps;
#define LNV_MEDIA_CAP_PLAY     (1u << 0)
#define LNV_MEDIA_CAP_PAUSE    (1u << 1)
#define LNV_MEDIA_CAP_STOP     (1u << 2)
#define LNV_MEDIA_CAP_NEXT     (1u << 3)
#define LNV_MEDIA_CAP_PREVIOUS (1u << 4)
#define LNV_MEDIA_CAP_SEEK     (1u << 5)
#define LNV_MEDIA_CAP_SET_RATE (1u << 6)

typedef uint32_t LnvMediaControlCmd;
#define LNV_MEDIA_CMD_PLAY     1u
#define LNV_MEDIA_CMD_PAUSE    2u
#define LNV_MEDIA_CMD_TOGGLE   3u
#define LNV_MEDIA_CMD_STOP     4u
#define LNV_MEDIA_CMD_NEXT     5u
#define LNV_MEDIA_CMD_PREVIOUS 6u
#define LNV_MEDIA_CMD_SEEK_TO  7u  /* args.position_ns is absolute target */
#define LNV_MEDIA_CMD_SEEK_REL 8u  /* args.delta_ns is signed offset */
#define LNV_MEDIA_CMD_SET_RATE 9u  /* args.playback_rate > 0 */

typedef struct LnvMediaControlsDesc {
    uint32_t size;             /* = sizeof(LnvMediaControlsDesc) */
    const char *app_id;        /* reverse-DNS or desktop bus suffix (required, bounded <= 128 B) */
    const char *display_name;  /* UTF-8 identity shown by OS (bounded <= 128 B) */
    bool enable_bg_audio;      /* hint for Android foreground service / iOS AVAudioSession */
} LnvMediaControlsDesc;

typedef struct LnvMediaMetadata {
    uint32_t size;             /* = sizeof(LnvMediaMetadata) */
    const char *title;         /* UTF-8, nullable, <= 512 B */
    const char *artist;        /* UTF-8, nullable, <= 512 B */
    const char *album;         /* UTF-8, nullable, <= 512 B */
    const char *track_id;      /* opaque stable id, nullable, <= 256 B */
    int64_t duration_ns;       /* <= 0 means unknown/live stream */
    const uint8_t *artwork_encoded;   /* optional PNG/JPEG bytes (<= 4 MiB); XOR with rgba */
    size_t artwork_encoded_len;
    const uint8_t *artwork_rgba;      /* optional tightly packed straight RGBA8 (<= 1024x1024) */
    uint32_t artwork_width;
    uint32_t artwork_height;
} LnvMediaMetadata;

typedef struct LnvMediaTimeline {
    int64_t position_ns;       /* >= 0 */
    int64_t duration_ns;       /* <= 0 unknown */
    double  playback_rate;     /* finite, > 0 when playing */
    int64_t sampled_mono_ns;   /* CLOCK_MONOTONIC timestamp for OS extrapolation */
} LnvMediaTimeline;

typedef struct LnvMediaControlEvent {
    LnvMediaControlCmd cmd;
    int64_t position_ns;       /* for SEEK_TO */
    int64_t delta_ns;          /* for SEEK_REL */
    double  playback_rate;     /* for SET_RATE */
} LnvMediaControlEvent;

typedef void (*LnvMediaControlCallback)(void *user, const LnvMediaControlEvent *ev);
```

函数签名（全部 `@thread owner thread`，回调一律在 **owner 线程** 经平台队列/唤醒派发，严禁在 OS/D-Bus 工作线程直接回调应用）：

- `lnv_media_controls_create(LnvPlatform *platform, LnvPlatformWindow *window, const LnvMediaControlsDesc *desc, LnvMediaControlCallback cb, void *user, LnvMediaControls **out)`
  - `window` 在支持无窗会话的平台可为 `NULL`（Windows 桌面 SMTC 依赖 `HWND` 时若 `window == NULL` 返回 `LNV_ERR_PRECONDITION`）。
  - 平台或 D-Bus 服务不可用时返回 `LNV_ERR_UNSUPPORTED`（应用静默降级）。
- `lnv_media_controls_destroy(LnvMediaControls *mc)`（接受 `NULL`；安全停线程并等待退出，不从回调内同步销毁自身，见 §5）。
- `lnv_media_controls_set_state(LnvMediaControls *mc, LnvMediaPlaybackState state, LnvMediaControlCaps caps)`
- `lnv_media_controls_set_metadata(LnvMediaControls *mc, const LnvMediaMetadata *meta)`
- `lnv_media_controls_set_timeline(LnvMediaControls *mc, const LnvMediaTimeline *timeline)`（内部限频：高频调用仅保留最新快照，按 OS 建议周期 ≤ 1 Hz 或状态/seek 跳变时立即提交）。

---

## 3. 各平台后端映射

| 平台 | 原生机制 | 关键约束与注意事项 |
| :--- | :--- | :--- |
| **Windows** | `ISystemMediaTransportControls`（通过 `ISystemMediaTransportControlsInterop::GetForWindow(HWND)` 获取，WinRT/COM C 绑定） | 无需打包 MSIX；`HWND` 销毁前须解绑并清空状态；封面经 `RandomAccessStreamReference` / 内存流传入；线程套间遵循 `COINIT_APARTMENTTHREADED`（不阻塞）。 |
| **macOS** | `MPNowPlayingInfoCenter` + `MPRemoteCommandCenter` | 须在主线程更新 Now Playing 字典与注册目标动作；销毁时逐项移除本实例添加的 handler target，避免野指针或误删其他控制器。 |
| **iOS** | 同 macOS `MPNowPlayingInfoCenter` + `MPRemoteCommandCenter` + `AVAudioSession`（`enable_bg_audio` 时配置 `AVAudioSessionCategoryPlayback`） | 处理 `AVAudioSessionInterruptionNotification`（来电暂停/恢复）与 `AVAudioSessionRouteChangeNotification`（耳机拔出自动暂停），需在应用 `Info.plist` 声明 `UIBackgroundModes = audio`。 |
| **Linux（MPRIS2）** | `org.mpris.MediaPlayer2` / `org.mpris.MediaPlayer2.Player`（经运行时 `dlopen("libdbus-1.so.3")`） | **全异步硬规则（对齐 `docs/architecture/08-threading.md` 与无阻塞原则）**：① 绝不在 owner 线程或渲染线程发起同步 D-Bus 阻塞调用；创建独立后台 D-Bus 线程管理连接、名称申请、属性变更信号与入站方法分发；② `DBUS_SESSION_BUS_ADDRESS` 为空或库缺失时立即返回 `LNV_ERR_UNSUPPORTED`；③ 设 `dbus_connection_set_exit_on_disconnect(..., FALSE)`，**绝不调用 `dbus_shutdown()`**；④ 入站方法（`Play`/`Pause`/`Seek`/`SetPosition` 等）深拷贝参数后投递至无锁/轻量队列并调用 `lnv_platform_wake`，由 owner 线程串行派发；⑤ 封面若转为临时文件路径，须放在 `0700` 专属目录并在更新/销毁时立即清理。 |
| **Android** | `MediaSession` + 前台 `Service`（`FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK`）+ 通知样式 + 音频焦点 / `ACTION_AUDIO_BECOMING_NOISY` | 与 `T7-AND-01` 后台播放协同；API 34+ 须声明 `FOREGROUND_SERVICE_MEDIA_PLAYBACK` 权限；封面缩放至 ≤ 512 px 避免 `TransactionTooLargeException`（Binder 上限 1 MB）。 |

---

## 4. 限频、边界与安全约束

- 所有字符串按 UTF-8 截断/拒绝超长（`title`/`artist`/`album` ≤ 512 B、`track_id` ≤ 256 B、`app_id`/`display_name` ≤ 128 B，非法 `app_id` 返回 `LNV_ERR_INVALID_ARGUMENT`）。
- `artwork_encoded` 上限 `4 MiB`，`artwork_rgba` 上限 `1024×1024`（`4 MiB`），同时传两者返回 `LNV_ERR_INVALID_ARGUMENT`；尺寸计算一律经 `lnv_mul_overflow_size`。
- `set_timeline` 内置合并与限频（默认 ≥ 1 s 节流，除非 `playback_rate` 变化、状态变更或位置与外推偏差 > 250 ms）。
- 音频回调（实时线程）**严禁**调用本模块任何函数。

---

## 5. 回调重入与生命周期

- 在派发 `LnvMediaControlCallback` 期间，若应用调用 `lnv_media_controls_destroy`，必须采用延迟销毁（或置标志退出后销毁），禁止在回调栈内释放自身内存。
- `lnv_media_controls_destroy` 在销毁后台线程前先置停机标志并唤醒（如 Linux `eventfd`/pipe），确保快速退出无死锁。
- 关联 `LnvPlatformWindow` 先于 `LnvMediaControls` 销毁时，内部自动解绑原生窗口句柄（后续状态更新返回 `LNV_ERR_PRECONDITION` 或安全忽略，待 OQ-2 确认）。

---

## 6. 验证计划

- Host 单测：参数校验、封面尺寸溢出检查、限频合并逻辑、模拟后端命令队列与回调内延迟销毁（ASan/TSan）。
- Linux CI：无 session bus 时如实返回 `LNV_ERR_UNSUPPORTED`；在临时 `dbus-run-session` 下验证 MPRIS 异步注册、`org.mpris.MediaPlayer2.Player` 属性读回与 `Play`/`Pause`/`Seek` 方法入站投递（零阻塞、TSan 干净）。
- 桌面与移动真机：Windows 11 SMTC 浮窗、macOS/iOS 控制中心、Android 13/16 锁屏通知与耳机拔出（`TR-VAL-01`）。

---

## 7. 开放问题（交 Claude 审定）

- **OQ-1（头文件与事件通道）**：独立 `include/lunivect/media_controls.h` 还是并入 `platform.h`？使用独立 `LnvMediaControlCallback`（本文）还是统一推入 `LnvPlatform` 事件循环 `LNV_EVENT_MEDIA_CONTROL`？建议独立头文件 + 独立回调（避免无媒体需求的应用污染 `LnvEvent` 枚举）。
- **OQ-2（窗口销毁顺序）**：`window` 先销毁时，`mc` 后续更新返回 `LNV_ERR_PRECONDITION`（严格）还是自动清零窗口并继续保留（宽容）？建议严格返回 `LNV_ERR_PRECONDITION`。
- **OQ-3（Android 前台服务打包）**：是否在 `T7-AND-01` 的 Prefab AAR 中直接附带可选的 `LnvMediaPlaybackService`（Java 类）与清单合并模板？建议是，并在不需要后台播放的应用中保持禁用。
