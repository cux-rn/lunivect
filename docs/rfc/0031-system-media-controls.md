# RFC-0031 · 全平台系统媒体控制（SMTC / Now Playing / MPRIS / MediaSession）

- **状态**：Accepted（2026-12-21，Claude，PR #380）
- **任务**：`T5-OPUS-B`（Opus 参考应用工作包 B；Phase 5 / Phase 7 移动端协同）
- **起草**：Neon（2026-12-21）
- **审定**：Claude（2026-12-21，`OQ-1`–`OQ-3` 已定案，见 §7）
- **关联文档**：`docs/architecture/08-threading.md`、`docs/api/01-c-api-conventions.md`、`RFC-0021`、`RFC-0026`（Linux 内部共享异步 D-Bus 线程约定）

---

## 1. 背景与模块边界

音乐播放器、视频播放器等应用需要与操作系统原生媒体控制中心打通：锁屏卡片、系统音量浮窗、键盘媒体键、蓝牙耳机按键、状态栏播放通知、随机/循环模式与进度条拖动（seek）。

当前仓库现状：在 `include/`、`src/`、`docs/` 均无 `SMTC`、`MPRIS`、`NowPlaying`、`MediaSession` 或 `MPRemoteCommand` 接口。

**模块归属与依赖边约束**：
- 放在 `Lunivect::Platform`，采用**独立公共头文件 `include/lunivect/media_controls.h`**，但**入站命令统一走 `LnvPlatform` 事件循环**（新增 `LNV_EVENT_MEDIA_CONTROL = 0x605u`，紧接 `LNV_EVENT_TRAY_ACTIVATED 0x603u` 与 `LNV_EVENT_APP_MENU_ACTIVATED 0x604u`），不使用独立回调（与托盘、应用菜单保持完全一致）。
- **零依赖** `Lunivect::Audio` / `Lunivect::Media` / `Lunivect::Image`（封面接收已编码 PNG/JPEG 字节或紧凑 RGBA8 像素缓冲）。
- **零新增硬运行时依赖**：Linux 经运行时 `dlopen("libdbus-1.so.3")` 且**与系统偏好、portal 共用一条内部异步 D-Bus 工作线程**；Windows **动态加载 WinRT 函数**（`RoGetActivationFactory` 等），不给 `lunivect.dll` 增加硬依赖。
- **与 `Audio` 模块的边界（DR 补充）**：Apple 平台上音频工作线程加入 Audio Workgroup（`os_workgroup_join`，防止调度到能效核导致爆音）属于 **`Lunivect::Audio` 实时线程职责**（已登记为 `T5-REF-14`），不在本 RFC 与 `media_controls.h` 范围内。

---

## 2. 公共 API 草案（`@stability experimental`）

### 2.1 事件类型（`include/lunivect/core/event.h`）

```c
#define LNV_EVENT_MEDIA_CONTROL 0x605u  /* LnvMediaControlEventData (RFC-0031) */
```

事件载荷（`include/lunivect/media_controls.h` 与 `event.h` 配套，遵守 `RFC-0021` 带 `size` 规范；**注**：若需避免 `event.h` 内联完整大结构，`LnvEvent` 中按现有成员级 `@stability experimental` 规范存放 `LnvMediaControlEventData` 指针或定长联合体成员，实现 PR 按 `sizeof(LnvEvent)` 门禁确认）：

```c
typedef struct LnvMediaControls LnvMediaControls;

typedef uint32_t LnvMediaPlaybackState;
#define LNV_MEDIA_PLAYBACK_STOPPED 0u
#define LNV_MEDIA_PLAYBACK_PAUSED  1u
#define LNV_MEDIA_PLAYBACK_PLAYING 2u

typedef uint32_t LnvMediaRepeatMode;
#define LNV_MEDIA_REPEAT_OFF   0u
#define LNV_MEDIA_REPEAT_TRACK 1u
#define LNV_MEDIA_REPEAT_ALL   2u

typedef uint32_t LnvMediaControlCaps;
#define LNV_MEDIA_CAP_PLAY        (1u << 0)
#define LNV_MEDIA_CAP_PAUSE       (1u << 1)
#define LNV_MEDIA_CAP_STOP        (1u << 2)
#define LNV_MEDIA_CAP_NEXT        (1u << 3)
#define LNV_MEDIA_CAP_PREVIOUS    (1u << 4)
#define LNV_MEDIA_CAP_SEEK        (1u << 5)
#define LNV_MEDIA_CAP_SET_RATE    (1u << 6)
#define LNV_MEDIA_CAP_SET_SHUFFLE (1u << 7)
#define LNV_MEDIA_CAP_SET_REPEAT  (1u << 8)

typedef uint32_t LnvMediaControlCmd;
#define LNV_MEDIA_CMD_PLAY        1u
#define LNV_MEDIA_CMD_PAUSE       2u
#define LNV_MEDIA_CMD_TOGGLE      3u
#define LNV_MEDIA_CMD_STOP        4u
#define LNV_MEDIA_CMD_NEXT        5u
#define LNV_MEDIA_CMD_PREVIOUS    6u
#define LNV_MEDIA_CMD_SEEK_TO     7u  /* position_ns is absolute target */
#define LNV_MEDIA_CMD_SEEK_REL    8u  /* delta_ns is signed offset */
#define LNV_MEDIA_CMD_SET_RATE    9u  /* playback_rate > 0 */
#define LNV_MEDIA_CMD_SET_SHUFFLE 10u /* shuffle boolean */
#define LNV_MEDIA_CMD_SET_REPEAT  11u /* repeat mode (OFF / TRACK / ALL) */

typedef uint32_t LnvMediaControlReason;
#define LNV_MEDIA_REASON_USER         0u /* media key, headset button, OS overlay */
#define LNV_MEDIA_REASON_INTERRUPTION 1u /* not used by any system since 2026-12-31: LNV_EVENT_AUDIO_INTERRUPTION */
#define LNV_MEDIA_REASON_OUTPUT_LOST  2u /* the same: LNV_EVENT_AUDIO_ROUTE_CHANGED */

typedef uint32_t LnvMediaControlsFlags;
#define LNV_MEDIA_CONTROLS_AUTO_AUDIO_FOCUS (1u << 0) /* without effect since 2026-12-31 (section 3, Android) */

typedef struct LnvMediaControlsDesc {
    uint32_t size;                /* = sizeof(LnvMediaControlsDesc) */
    const char *app_id;           /* reverse-DNS or desktop bus suffix (required, <= 128 B) */
    const char *display_name;     /* UTF-8 identity shown by OS (<= 128 B) */
    uint32_t flags;               /* LnvMediaControlsFlags */
    bool enable_bg_audio;         /* Android: a foreground service. iOS: the PLAYBACK session, unless the application has chosen one */
} LnvMediaControlsDesc;

LNV_INLINE LnvMediaControlsDesc lnv_media_controls_desc_default(void)
{
    LnvMediaControlsDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

typedef struct LnvMediaMetadata {
    uint32_t size;                /* = sizeof(LnvMediaMetadata) */
    const char *title;            /* UTF-8, nullable, <= 512 B */
    const char *artist;           /* UTF-8, nullable, <= 512 B */
    const char *album;            /* UTF-8, nullable, <= 512 B */
    const char *track_id;         /* opaque stable id, nullable, <= 256 B */
    int64_t duration_ns;          /* <= 0 means unknown/live stream */
    const uint8_t *artwork_encoded; /* optional PNG/JPEG bytes (<= 4 MiB); XOR with rgba */
    size_t artwork_encoded_len;
    const uint8_t *artwork_rgba;  /* optional tightly packed straight RGBA8 (<= 1024x1024) */
    uint32_t artwork_width;
    uint32_t artwork_height;
} LnvMediaMetadata;

LNV_INLINE LnvMediaMetadata lnv_media_metadata_default(void)
{
    LnvMediaMetadata m;
    memset(&m, 0, sizeof(m));
    m.size = (uint32_t)sizeof(m);
    return m;
}

typedef struct LnvMediaTimeline {
    uint32_t size;                /* = sizeof(LnvMediaTimeline) */
    int64_t position_ns;          /* >= 0 */
    int64_t duration_ns;          /* <= 0 unknown */
    double  playback_rate;        /* finite, > 0 when playing */
    int64_t sampled_mono_ns;      /* from lnv_time_now_ns() for OS extrapolation */
} LnvMediaTimeline;

LNV_INLINE LnvMediaTimeline lnv_media_timeline_default(void)
{
    LnvMediaTimeline t;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.playback_rate = 1.0;
    return t;
}

typedef struct LnvMediaControlEventData {
    uint32_t size;                /* = sizeof(LnvMediaControlEventData) */
    LnvMediaControlCmd cmd;
    LnvMediaControls *controls;   /* handle that emitted this event (never dereference if destroyed) */
    LnvMediaControlReason reason;
    bool can_resume;              /* valid when reason == INTERRUPTION (transient loss / interruption ended) */
    bool shuffle;                 /* for SET_SHUFFLE */
    uint8_t _pad[2];
    LnvMediaRepeatMode repeat;    /* for SET_REPEAT */
    uint32_t _pad2;
    int64_t position_ns;          /* for SEEK_TO */
    int64_t delta_ns;             /* for SEEK_REL */
    double  playback_rate;        /* for SET_RATE */
} LnvMediaControlEventData;

LNV_INLINE LnvMediaControlEventData lnv_media_control_event_data_default(void)
{
    LnvMediaControlEventData e;
    memset(&e, 0, sizeof(e));
    e.size = (uint32_t)sizeof(e);
    return e;
}
```

### 2.2 控制函数（全部 `@thread owner thread`）

- `lnv_media_controls_create(LnvPlatform *platform, LnvPlatformWindow *window, const LnvMediaControlsDesc *desc, LnvMediaControls **out)`
  - `window` 在支持无窗会话的平台可为 `NULL`（Windows 桌面 SMTC 依赖 `HWND` 时若 `window == NULL` 返回 `LNV_ERR_PRECONDITION`，且操作系统显示的是可执行文件 / AUMID 身份，`app_id` / `display_name` 不覆盖该显示名称）。
  - 同一 `platform` 仅允许同时存在一个活跃 `LnvMediaControls`，创建第二个返回 `LNV_ERR_BUSY`（勘误：2026-12-22，Claude，PR #398）。
  - Linux 上 `create` **绝不阻塞 owner 线程**（勘误：2026-12-22，Claude，PR #398）：无总线地址或已知连接失败时返回 `LNV_ERR_UNSUPPORTED`；仍在连接时返回 `LNV_OK`，此后若连接或 `RequestName` 失败，后续 `set_*` 返回 `LNV_ERR_IO` 并只写一次日志。
- `lnv_media_controls_destroy(LnvMediaControls *mc)`（接受 `NULL`；**同时丢弃平台事件队列中属于该 `mc` 的未派发 `LNV_EVENT_MEDIA_CONTROL` 事件**，与 `lnv_platform_tray_destroy` 一致）。
- `lnv_media_controls_set_state(LnvMediaControls *mc, LnvMediaPlaybackState state, LnvMediaControlCaps caps)`。
- `lnv_media_controls_set_shuffle_repeat(LnvMediaControls *mc, bool shuffle, LnvMediaRepeatMode repeat)`（同步 SMTC / MPRIS `Shuffle` 与 `LoopStatus` / `MPRemoteCommandCenter` / `MediaSession`）。
- `lnv_media_controls_set_metadata(LnvMediaControls *mc, const LnvMediaMetadata *meta)`
- `lnv_media_controls_set_timeline(LnvMediaControls *mc, const LnvMediaTimeline *timeline)`（`sampled_mono_ns` 取自 **`lnv_time_now_ns()`**；内部限频 ≤ 1 Hz，状态变更/倍速变化或偏差 > 250 ms 时立即提交）。

---

## 3. 各平台后端映射与内部约定

| 平台 | 原生机制 | 关键约束与注意事项 |
| :--- | :--- | :--- |
| **Windows** | `ISystemMediaTransportControls`（`ISystemMediaTransportControlsInterop::GetForWindow(HWND)`） | **动态加载 WinRT 函数**（`LoadLibraryW` + `GetProcAddress` 解析 `RoGetActivationFactory`、`WindowsCreateStringReference`、`WindowsDeleteString` 等），**不给 `lunivect.dll` 增加硬依赖**；无需打包 MSIX；`HWND` 销毁前解绑并清空状态；封面经内存流传入；遵守 `COINIT_APARTMENTTHREADED`（不阻塞）。 |
| **macOS** | `MPNowPlayingInfoCenter` + `MPRemoteCommandCenter`（`media_controls_apple.m`，和 iOS 同一份） | 信息中心属于整个进程，所以每个进程只有一个 `LnvMediaControls`，第二个返回 `LNV_ERR_BUSY`；必须在主线程创建，否则 `LNV_ERR_WRONG_THREAD`；`window` 可以是 NULL。按钮按能力位加、去；应用不说新位置时，位置由系统按速率自己走；`STOPPED` 清空；销毁时去掉全部按钮。支持 shuffle/repeat。只有用到的程序才链接 MediaPlayer。 |
| **iOS** | 同 macOS；`enable_bg_audio` 而应用没有用 `lnv_platform_set_audio_session` 选过类别时，设成 `PLAYBACK` | **打断和拔耳机不走这里**（2026-12-30 修订）：它们和有没有媒体控件无关，走 `LNV_EVENT_AUDIO_INTERRUPTION`、`LNV_EVENT_AUDIO_ROUTE_CHANGED`（RFC-0025 §8.5.2），声音引擎自己先处理好；同一件事不发两次，所以 iOS 不发 `REASON_INTERRUPTION`、`REASON_OUTPUT_LOST`。锁屏上能看见的条件是系统定的：类别是 `PLAYBACK`、真的放过声音、至少有一个按钮；锁屏以后还要接着放，应用的 `Info.plist` 须声明 `UIBackgroundModes = audio`。 |
| **Linux（MPRIS2）** | `org.mpris.MediaPlayer2` / `org.mpris.MediaPlayer2.Player`（含 `Shuffle`、`LoopStatus`，运行时 `dlopen("libdbus-1.so.3")`） | **平台内部约定（共用异步 D-Bus 线程，落实 `09-gaps`“D-Bus 改异步”）**：MPRIS、系统偏好与 portal **共用同一条内部异步 D-Bus 工作线程与连接**，禁止各功能另开线程与连接；绝不在 owner/渲染线程发起同步 D-Bus 阻塞调用；总线或库缺失返回 `LNV_ERR_UNSUPPORTED`；`dbus_connection_set_exit_on_disconnect(..., FALSE)` 且**绝不调用 `dbus_shutdown()`**；入站方法深拷贝后投递至平台事件队列并 `lnv_platform_wake`；封面临时文件放 `0700` 目录并在更新/销毁时立即清理。 |
| **Android** | `MediaSession` + `MediaStyle` 通知 + 可选的前台服务 `LnvMediaPlaybackService`（类型 `mediaPlayback`） | **焦点和拔耳机不走这里**（2026-12-31 修订，和 iOS 一样）：声音引擎自己请求焦点、自己停和接着放，应用听的是 `LNV_EVENT_AUDIO_INTERRUPTION`、`LNV_EVENT_AUDIO_ROUTE_CHANGED`（RFC-0025 §8.5.2）；没有媒体控件的程序也一样，`AUTO_AUDIO_FOCUS` 不再有作用。服务的类随 AAR 走，但清单里没有：要在后台接着放的应用自己在清单里声明它和 `FOREGROUND_SERVICE`、`FOREGROUND_SERVICE_MEDIA_PLAYBACK` 两个权限，再设 `enable_bg_audio`；没有声明就只有普通通知，日志里说一句。`PLAYING` 时服务在前台，暂停 10 分钟后放开；系统不许启动服务时（在后台开始放）退回普通通知。媒体通知不受 `POST_NOTIFICATIONS` 限制，没有给也能放。封面缩到 ≤ 512 px 防 `TransactionTooLargeException`。每个进程一个，第二个返回 `LNV_ERR_BUSY`。 |

---

## 4. 限频、边界与安全约束

- 所有字符串按 UTF-8 截断/拒绝超长（`title`/`artist`/`album` ≤ 512 B、`track_id` ≤ 256 B、`app_id`/`display_name` ≤ 128 B，非法 `app_id` 返回 `LNV_ERR_INVALID_ARGUMENT`）。
- `artwork_encoded` 上限 `4 MiB`，`artwork_rgba` 上限 `1024×1024`（`4 MiB`），同时传两者返回 `LNV_ERR_INVALID_ARGUMENT`；尺寸计算一律经 `lnv_mul_overflow_size`。
- `set_timeline` 拒绝非有限 `playback_rate` 或 `position_ns < 0`，默认 ≥ 1 s 节流（状态/倍速变化或偏差 > 250 ms 立即提交）；`sampled_mono_ns` 明确使用 `lnv_time_now_ns()` 单调时钟域。
- 音频回调（实时线程）**严禁**调用本模块任何函数。

---

## 5. 生命周期与队列清理

因所有入站命令改走 `LnvPlatform` 事件循环（`LNV_EVENT_MEDIA_CONTROL`），由 `LnvApp` / owner 线程事件泵统一串行分发，**不存在“在内部回调栈上同步销毁自身”的重入问题**。
- `lnv_media_controls_destroy(mc)` 清理平台后端注册、向共用异步 D-Bus 线程投递注销请求（若启用），并清除平台队列中所有指向 `mc` 的待派发 `LNV_EVENT_MEDIA_CONTROL` 事件（与 `lnv_platform_tray_destroy` 同规则）。
- 关联 `LnvPlatformWindow` 先于 `LnvMediaControls` 销毁时，内部自动解绑窗口句柄，**后续状态更新严格返回 `LNV_ERR_PRECONDITION`**（`OQ-2`）。

---

## 6. 验证计划

- Host 单测：参数校验、封面尺寸溢出检查、`size` 前向兼容、shuffle/repeat 状态、`reason`/`can_resume` 事件字段、限频合并逻辑、先销毁 `window` 后返回 `LNV_ERR_PRECONDITION`、销毁 `mc` 丢弃已入队事件（ASan/TSan）。
- Linux CI：无 session bus 返回 `LNV_ERR_UNSUPPORTED`；在临时 `dbus-run-session` 下验证与系统偏好共用单一异步 D-Bus 线程完成 MPRIS 注册、属性读回（含 `Shuffle`/`LoopStatus`）与 `Play`/`Pause`/`Seek` 事件投递（TSan 干净）。
- Windows：验证 `lunivect.dll` 导入表无新增硬 WinRT 依赖（动态加载生效）。
- 桌面与移动真机：Windows 11 SMTC 浮窗、macOS/iOS 控制中心与来电/耳机中断、Android 13/16 锁屏通知与音频焦点短暂/永久失焦区分（`TR-VAL-01`）。

---

## 7. 开放问题定案（2026-12-21，Claude）

- **OQ-1（已定案）**：采用独立头文件 `include/lunivect/media_controls.h`，但入站命令**统一走平台事件循环 `LNV_EVENT_MEDIA_CONTROL = 0x605u`**（不用独立回调），事件结构携带 `size` 与 `LnvMediaControls *` 句柄，与托盘/应用菜单一致并天然消除重入问题。
- **OQ-2（已定案）**：`window` 先于 `mc` 销毁时，后续更新**严格返回 `LNV_ERR_PRECONDITION`**。
- **OQ-3（已定案）**：在 `T7-AND-01` 的 Prefab AAR 中附带可选的 `LnvMediaPlaybackService`，仅在应用显式声明启用时合并进清单。
