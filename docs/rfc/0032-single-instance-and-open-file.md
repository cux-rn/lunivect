# RFC-0032 · 单实例检测、本地 IPC 转发、入站打开文件与保持唤醒

- **状态**：Accepted（2026-12-21，Claude，PR #380）
- **任务**：`T5-OPUS-C`（Opus 参考应用工作包 C；Phase 5）
- **起草**：Neon（2026-12-21）
- **审定**：Claude（2026-12-21，`OQ-1`–`OQ-3` 已定案，见 §6）
- **关联文档**：`docs/api/01-c-api-conventions.md`、`docs/architecture/08-threading.md`、`RFC-0021`、`RFC-0025` §7（复用 `LnvPlatformFile`）、`RFC-0026`

---

## 1. 背景与目标

桌面播放器、编辑器、PDF 查看器等应用在用户双击关联文件时，必须避免启动第二个进程抢占独占音频设备或损坏数据库，并且满足轻量快启原则：

1. **零平台开销的早期单实例检测**：在初始化 SDL 与 GPU **之前**即可判定自己是否为第二实例，转发参数后几毫秒内以退出码 0 退出；
2. **命令行参数与激活令牌转发**：第二实例经框架内部本地 IPC 转发 `argc/argv`、`working_dir` 以及 Wayland `XDG_ACTIVATION_TOKEN` / X11 `DESKTOP_STARTUP_ID` 激活令牌（**不对外暴露任何原始套接字 API**）；
3. **已有窗口提到前台**：主实例借助激活令牌（Wayland `xdg_activation_v1` / X11 startup notification）或 Windows `AllowSetForegroundWindow` 合法激活窗口；
4. **统一入站“打开文件 / URI”事件**：同时承接第二实例转发、macOS `application:openFile:` / `openFiles:` / `openURLs:`、Android `Intent.ACTION_VIEW` 与 iOS `openURLContexts`；移动端 URI 直接复用 **`RFC-0025` §7 已定案的 `LnvPlatformFile`（`lnv_platform_file_open_uri`）** 读取；
5. **保持唤醒（屏幕常亮 / 防系统睡眠）接口**：配合 PR `#381`（`KI-1095` 默认允许屏保），为视频播放、演示、下载等应用提供显式声明接口（§2.3）。

---

## 2. 公共 API 草案（`@stability experimental`）

### 2.1 统一入站事件（`include/lunivect/core/event.h`）

新增事件类型 `LNV_EVENT_OPEN_FILES`（接在 `LNV_EVENT_MEDIA_CONTROL 0x605u` 之后，为 `0x606u`；UTF-8 路径或 URI 字符串深拷贝归 `LnvEvent` 内部缓冲所有，回调结束后失效，与 `LNV_EVENT_DROP_*` 同生命周期）：

- 字段（`LnvOpenFilesEventData`）：
  - `const char *const *paths;`
  - `uint32_t count;`
  - `bool from_second_instance;`
  - `const char *working_dir;`（可空，仅第二实例转发时提供，用于解析相对路径）
  - `const char *activation_token;`（可空，仅第二实例转发时提供：Wayland `XDG_ACTIVATION_TOKEN` 或 X11 `DESKTOP_STARTUP_ID`，供主实例调用 `lnv_platform_window_raise`）。

### 2.2 两阶段单实例守卫（`Lunivect::Platform`，不依赖 `LnvPlatform`）

```c
typedef struct LnvSingleInstance LnvSingleInstance;

typedef struct LnvSingleInstanceDesc {
    uint32_t size;              /* = sizeof(LnvSingleInstanceDesc) */
    const char *app_id;         /* required: ASCII [A-Za-z0-9._-], 1..128 bytes */
    int argc;                   /* caller's main() argc (optional; 0 if none) */
    const char *const *argv;    /* UTF-8 argv (Windows callers pass GetCommandLineW-converted UTF-8) */
    const char *working_dir;    /* optional UTF-8 cwd for resolving relative file paths */
    uint32_t forward_timeout_ms;/* 0 = default (2000 ms), clamped to [100, 10000] */
} LnvSingleInstanceDesc;

LNV_INLINE LnvSingleInstanceDesc lnv_single_instance_desc_default(void)
{
    LnvSingleInstanceDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    return d;
}

/**
 * Acquire per-user single-instance lock WITHOUT initializing LnvPlatform, SDL, or GPU.
 * Second instances read XDG_ACTIVATION_TOKEN (Wayland) / DESKTOP_STARTUP_ID (X11), forward
 * argv/working_dir/token over internal local IPC, set `*out_is_primary = false` with
 * `*out_handle = NULL`, and return LNV_OK so main() can exit within milliseconds.
 *
 * @thread owner thread of `ctx` (may be called at the very start of main()).
 * @ownership Caller destroys `*out_handle` with lnv_single_instance_destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_TIMEOUT,
 *         LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_single_instance_acquire(LnvContext *ctx,
                                              const LnvSingleInstanceDesc *desc,
                                              LnvSingleInstance **out_handle,
                                              bool *out_is_primary);

/**
 * Attach an LnvPlatform to begin dispatching LNV_EVENT_OPEN_FILES on the platform event loop.
 * Messages received before attachment are queued in a bounded FIFO (max 16 messages; excess
 * dropped with a warning log) and flushed after attachment.
 * Pass `platform = NULL` to detach before destroying the platform.
 *
 * @thread owner thread @ownership Borrows `inst` and `platform`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 */
LNV_API LnvResult lnv_single_instance_attach_platform(LnvSingleInstance *inst,
                                                      LnvPlatform *platform);

/** Release the single-instance lock and stop the internal IPC listener. Accepts NULL. */
LNV_API void lnv_single_instance_destroy(LnvSingleInstance *inst);

/**
 * Raise/activate a window, honoring foreground-activation handoff when invoked from
 * LNV_EVENT_OPEN_FILES:
 * - Wayland: consumes `activation_token` via `xdg_activation_v1` (NULL falls back to best effort);
 * - X11: consumes `activation_token` (`DESKTOP_STARTUP_ID`) for startup notification + `_NET_ACTIVE_WINDOW`;
 * - Windows: pairs with second-instance `AllowSetForegroundWindow(primary_pid)` + `SetForegroundWindow`.
 *
 * @thread owner thread @ownership Borrows `platform`, `window`, and nullable `activation_token`.
 */
LNV_API LnvResult lnv_platform_window_raise(LnvPlatform *platform,
                                            LnvPlatformWindow *window,
                                            const char *activation_token);
```

- **`LnvAppDesc` 便捷集成（`OQ-1`）**：可在 `LnvAppDesc` 尾部追加**指针**字段 `const LnvSingleInstanceDesc *single_instance`（按 `A1` 禁止按值嵌入），由 `LnvApp` 自动完成 `acquire` + `attach_platform`。
- **不暴露任何原始套接字/管道句柄**：IPC 协议、监听线程、连接清理全部封装在 `src/platform/`（或 Core 内部共享小单元，避免拉入 SDL）内部。
- 主实例收到转发消息后，在后台接收线程校验并深拷贝负载；若尚未 `attach_platform`，暂存入上限 **16 条**的 FIFO（超出丢弃并记告警日志）；接入平台后推入平台队列并 `lnv_platform_wake`，最终在 owner 线程派发 `LNV_EVENT_OPEN_FILES`。

### 2.3 保持唤醒接口（`include/lunivect/platform.h`）

PR `#381` 修复了 `KI-1095`（默认允许屏保，不再静默禁用）。显式“保持唤醒”公共接口定稿如下（视频播放、演示、下载类应用按需开启，用完切回 `OFF`；平台销毁时自动释放）：

```c
typedef uint32_t LnvKeepAwake;
#define LNV_KEEP_AWAKE_OFF     0u /* allow screensaver and system sleep (default) */
#define LNV_KEEP_AWAKE_DISPLAY 1u /* keep display on (also keeps system awake) */
#define LNV_KEEP_AWAKE_SYSTEM  2u /* prevent idle system sleep; display may turn off */

/**
 * Request or release an OS idle/display keep-awake assertion for this platform instance.
 * Automatically released on lnv_platform_destroy.
 * @thread owner thread @ownership Borrows `platform`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD.
 */
LNV_API LnvResult lnv_platform_set_keep_awake(LnvPlatform *platform, LnvKeepAwake kind);
```

| 平台 | `LNV_KEEP_AWAKE_DISPLAY` | `LNV_KEEP_AWAKE_SYSTEM` |
| :--- | :--- | :--- |
| **Windows** | `SetThreadExecutionState(ES_CONTINUOUS \| ES_DISPLAY_REQUIRED \| ES_SYSTEM_REQUIRED)` | `SetThreadExecutionState(ES_CONTINUOUS \| ES_SYSTEM_REQUIRED)` |
| **macOS** | `IOPMAssertionCreateWithName(kIOPMAssertionTypeNoDisplaySleep)` | `IOPMAssertionCreateWithName(kIOPMAssertionTypeNoIdleSleep)` |
| **Linux** | `SDL_DisableScreenSaver()` + 桌面 `org.freedesktop.ScreenSaver` / Wayland `zwp_idle_inhibit_manager_v1`（不可用时仅退回 SDL 接口并在不支持系统睡眠抑制时返回 `UNSUPPORTED`） | `org.freedesktop.login1` / `org.freedesktop.PowerManagement.Inhibit`（经共用异步 D-Bus 线程）或返回 `LNV_ERR_UNSUPPORTED` |
| **Android** | `WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON` | `LNV_ERR_UNSUPPORTED`（2026-12-31 改：熄屏以后系统照样会停掉后台的程序，单有 `WakeLock` 没有用；要接着放声音用 RFC-0031 的前台服务） |
| **iOS** | `UIApplication.sharedApplication.idleTimerDisabled = YES` | 系统不支持独立后台防睡眠（返回 `LNV_ERR_UNSUPPORTED`） |

---

## 3. 各平台单实例与入站打开文件来源

| 平台 | 单实例锁与内部本地 IPC | 前台激活 | 系统级打开文件来源 |
| :--- | :--- | :--- | :--- |
| **Windows** | 命名互斥量 `Local\lnv_si_<sha256(app_id+user_sid)>` + 仅限当前用户 SID DACL 的命名管道 `\\.\pipe\lnv_si_<hash>` | 第二实例查询主实例 PID 并调 `AllowSetForegroundWindow(pid)`；主实例 `SetForegroundWindow`（必要时 `ShowWindow(SW_RESTORE)`） | 命令行 argv（含文件关联双击）经第二实例转发 |
| **macOS** | **受 `sockaddr_un.sun_path` 104 字节上限约束**：优先在短 `0700` 目录（如 `/tmp/lnv-<uid>/`）创建短哈希套接字名（`s-<16hex>.sock`，`0600`），避免超长 `$TMPDIR` 截断；拼接前严格检查 `< sizeof(sun_path)`，超长则回退更短目录或返回 `LNV_ERR_LIMIT_EXCEEDED`（绝不静默截断）。配 `flock` 防竞态 | `NSApp activateIgnoringOtherApps:` / `orderFrontRegardless` | **`application:openFile:`、`application:openFiles:`、`application:openURLs:`**（Launch Services 原生注入，Cocoa 层统一转为 `LNV_EVENT_OPEN_FILES` 并与 SDL3 `SDL_EVENT_DROP_FILE` 去重） |
| **Linux** | `$XDG_RUNTIME_DIR/lunivect/`（校验长度与权限，缺失退回 `0700` `/tmp/lunivect-<uid>/`）下 `flock` + `0600` Unix 域套接字 | 读取并转发 `XDG_ACTIVATION_TOKEN`（Wayland `xdg_activation_v1`）或 `DESKTOP_STARTUP_ID`（X11 startup notification + `_NET_ACTIVE_WINDOW`） | 命令行 argv / `.desktop` `%U` `%F` 启动参数转发 |
| **Android** | 系统 `launchMode="singleTask"` / `singleTop`（`acquire` 恒返 `is_primary = true`） | 系统 Intent 拉起 | `Activity.onCreate` / `onNewIntent` 的 `Intent.ACTION_VIEW` URI（统一转为 `LNV_EVENT_OPEN_FILES`；同一个 Intent 只说一次，从最近任务里再打开不重说） |
| **iOS** | 系统原生单实例（`acquire` 恒返 `is_primary = true`） | 系统拉起 | `scene(_:openURLContexts:)`、启动时的 `connectionOptions.urlContexts`，没有场景的程序是 `application(_:open:options:)`（转为 `LNV_EVENT_OPEN_FILES`；文件的 `NSURL` 留着，读写照用户选过的文件）|

### 3.1 移动端 URI 只读打开（复用 `RFC-0025` §7，不重复造接口）

已核查仓库现状：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md:644-747`（Accepted）已定案 **`LnvPlatformFile`** 与 `lnv_platform_file_open_uri(platform, uri_utf8, open_flags, &file)` / `read` / `write` / `seek` / `size` / `close`（目前尚未落入 `include/lunivect/platform.h`，随 `T7-AND-01` / `T7-IOS-01` 实现）。
- `LNV_EVENT_OPEN_FILES` 在 Android 送达 `content://` URI（经 `ContentResolver.openFileDescriptor`）、在 iOS 送达安全作用域 URL（配对 `startAccessingSecurityScopedResource` / `stopAccessingSecurityScopedResource`）。
- 应用直接调用 **`lnv_platform_file_open_uri(platform, uri, LNV_PLATFORM_FILE_READ, &f)`** 按只读流读取（`LNV_PLATFORM_MAX_URI_BYTES = 8192u`），本 RFC 不另起第二套 URI 流接口。

---

## 4. 协议安全边界与 Fuzz 要求

内部 IPC 协议视为**不可信输入**（防同用户恶意进程发畸形包）：

- 固定小头（魔数、版本、负载长度、主实例 PID）；
- **硬上限**：单条消息 ≤ `64 KiB`、参数个数 `argc` ≤ `64`、单个参数 / `working_dir` ≤ `4 KiB`、`activation_token` ≤ `256 B`、未接入平台前暂存队列 ≤ `16` 条、拒绝嵌入 NUL 的参数字节（除分隔符）、严格整数溢出检查；
- 监听线程单连接读超时 `500 ms`，并发接受上限 `4`，防止慢客户端占死监听；
- 检查 Unix 域套接字目录属主为当前 UID 且权限 `0700`（拒绝符号链接），strict 检查 `sun_path < sizeof(addr.sun_path)`（macOS `104` 字节上限），Windows 管道使用仅当前用户 SID 的安全描述符；
- **必须**配备 `fuzz_single_instance_ipc` 解码器 fuzz 目标并纳入 CI 门禁。

---

## 5. 验证计划

- Host 单测：协议编解码往返（含 `activation_token`）、超限/截断/嵌入 NUL/错魔数拒绝、`attach_platform` 前 16 条队列上限与接入后冲刷、不初始化 `LnvPlatform`/SDL 即完成第二实例转发退出、macOS 长 `$TMPDIR` 路径长度守卫、并发启动竞态、`lnv_platform_set_keep_awake` 参数校验与销毁自动释放。
- `fuzz_single_instance_ipc`：ASan + UBSan 零崩溃。
- 真机/桌面验证（`TR-VAL-01`）：Windows 双击关联文件拉起主窗口并置前、macOS Finder 打开文件（`openFile` 去重）、Linux Wayland `XDG_ACTIVATION_TOKEN` 提焦转发、Android `Intent.ACTION_VIEW` + `lnv_platform_file_open_uri` 只读打开 `content://` URI。

---

## 6. 开放问题定案（2026-12-21，Claude）

- **OQ-1（已定案：两阶段解耦）**：归属 `Lunivect::Platform`，`LnvAppDesc` 尾追加指针 `const LnvSingleInstanceDesc *single_instance`（按 `A1`）。但 `lnv_single_instance_acquire` **不依赖 `LnvPlatform`**（只收 `LnvContext *`），确保第二实例在初始化 SDL/GPU 之前几毫秒内退出；再通过 `lnv_single_instance_attach_platform` 接入平台并冲刷有界（16 条）队列。
- **OQ-2（已定案）**：锁已被持有但主实例卡死/超时时，第二实例返回 **`LNV_ERR_TIMEOUT`**，不兜底启动第二个实例。
- **OQ-3（已定案，2027-01-01 实现）**：Cocoa 层统一将 Finder 打开文件事件转为 `LNV_EVENT_OPEN_FILES` 并与 SDL3 `SDL_EVENT_DROP_FILE` 去重。做法：SDL 自己接 `openFile:` 和 `openURLs:`，变成没有窗口的拖入事件；拖进窗口的总带着窗口号，所以分得开，不用再接第二份，也就没有重复。一次取事件里来的合成一个 `LNV_EVENT_OPEN_FILES`。程序没开时双击文件，第一次取事件就有它。
