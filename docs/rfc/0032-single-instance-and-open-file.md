# RFC-0032 · 单实例检测、本地 IPC 参数转发与入站打开文件事件

- **状态**：Draft（待 Claude 审定；**接受前不编写任何实现代码**）
- **任务**：`T5-OPUS-C`（Opus 参考应用工作包 C；Phase 5）
- **起草**：Neon（2026-12-21）
- **审定**：待 Claude 审定（开放问题见 §6）
- **关联文档**：`docs/api/01-c-api-conventions.md`、`docs/architecture/08-threading.md`、`RFC-0026`

---

## 1. 背景与目标

桌面播放器、编辑器、PDF 查看器等应用在用户双击关联文件时，必须避免启动第二个进程去争抢独占音频设备或覆盖数据库，而是：

1. **单实例检测**：基于经校验的 `app_id`（按当前用户会话隔离）；
2. **命令行参数转发**：第二个实例通过**框架内部本地 IPC** 将 `argc/argv` 发给已运行实例后立即以退出码 0 退出（**不对外暴露任何原始套接字 API**）；
3. **已有窗口提到前台**：已运行实例收到通知后可将主窗口激活到前台（含 Windows `AllowSetForegroundWindow` 权限交接）；
4. **统一入站“打开文件 / URI”事件**：同时承接第二实例转发的文件路径、macOS `application:openFile:` / `openFiles:` / `openURLs:` 文件关联启动、以及 Android `Intent.ACTION_VIEW`（与 `T7-AND-01` 对齐）。

---

## 2. 公共 API 草案（`@stability experimental`）

### 2.1 统一入站事件（`include/lunivect/core/event.h`）

新增事件类型 `LNV_EVENT_OPEN_FILES`（仅包含 UTF-8 路径或 URI 字符串数组；深拷贝归 `LnvEvent` 内部缓冲所有，回调结束后失效，与 `LNV_EVENT_DROP_*` 同生命周期）：

- 字段：`const char *const *paths;`、`uint32_t count;`、`bool from_second_instance;`、`const char *working_dir;`（可空，仅第二实例转发时提供，供主实例解析相对路径）。

### 2.2 单实例守卫（`include/lunivect/platform.h` 或 `app.h`，见 OQ-1）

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

/**
 * Acquire per-user single-instance lock. If another instance already owns `app_id`,
 * forwards argv/working_dir over internal local IPC (bounded) and sets `*out_is_primary = false`
 * with `*out_handle = NULL` so the caller can exit cleanly.
 *
 * @thread owner thread @ownership Caller destroys `*out_handle` with lnv_single_instance_destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_TIMEOUT,
 *         LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_single_instance_acquire(LnvPlatform *platform,
                                              const LnvSingleInstanceDesc *desc,
                                              LnvSingleInstance **out_handle,
                                              bool *out_is_primary);

/** Release the single-instance lock and stop the internal IPC listener. Accepts NULL. */
LNV_API void lnv_single_instance_destroy(LnvSingleInstance *inst);

/**
 * Raise/activate a window, honoring foreground-activation handoff when invoked from
 * LNV_EVENT_OPEN_FILES (Windows AllowSetForegroundWindow).
 * @thread owner thread @ownership Borrows `platform` and `window`.
 */
LNV_API LnvResult lnv_platform_window_raise(LnvPlatform *platform, LnvPlatformWindow *window);
```

- **不暴露任何原始套接字/管道句柄**：IPC 协议、监听线程、连接清理全部封装在 `src/platform/` 内部。
- 主实例收到转发消息后，在后台接收线程校验并深拷贝负载，推入平台队列并 `lnv_platform_wake`，最终在 owner 线程派发 `LNV_EVENT_OPEN_FILES`（若第二实例转发时携带有 `pid`，Windows 上先由第二实例调 `AllowSetForegroundWindow(primary_pid)`）。

---

## 3. 各平台实现与入站打开文件来源

| 平台 | 单实例锁与内部本地 IPC | 前台激活 | 系统级打开文件来源 |
| :--- | :--- | :--- | :--- |
| **Windows** | 命名互斥量 `Local\lnv_si_<sha256(app_id+user_sid)>` + 仅限当前用户 SID DACL 的命名管道 `\\.\pipe\lnv_si_<hash>` | 第二实例查询主实例 PID 并调 `AllowSetForegroundWindow(pid)`；主实例 `SetForegroundWindow`（必要时 `ShowWindow(SW_RESTORE)`） | 命令行 argv（含文件关联双击）经第二实例转发 |
| **macOS** | `$TMPDIR` 或 `~/Library/Caches` 下 `0700` 目录的 Unix 域套接字 `0600`（`flock` 防竞态） | `NSApp activateIgnoringOtherApps:` / `orderFrontRegardless` | **`application:openFile:`、`application:openFiles:`、`application:openURLs:`**（Launch Services 原生注入，单实例由系统本身保证，事件仍统一转为 `LNV_EVENT_OPEN_FILES`） |
| **Linux** | `$XDG_RUNTIME_DIR/lunivect/`（缺失退回 `0700` `/tmp/lunivect-<uid>/`）下 `flock` + `0600` Unix 域套接字 | `xdg_activation_v1`（Wayland）或 `_NET_ACTIVE_WINDOW`（X11） | 命令行 argv / `.desktop` `%U` `%F` 启动参数转发 |
| **Android** | 系统 `launchMode="singleTask"` / `singleTop`（`acquire` 恒返 `is_primary = true`，不做跨进程 IPC） | 系统 Intent 拉起 | `Activity.onCreate` / `onNewIntent` 的 `Intent.ACTION_VIEW` URI（统一转为 `LNV_EVENT_OPEN_FILES`） |
| **iOS** | 系统原生单实例（`acquire` 恒返 `is_primary = true`） | 系统拉起 | `scene(_:openURLContexts:)` / `application(_:open:options:)`（转为 `LNV_EVENT_OPEN_FILES`） |

---

## 4. 协议安全边界与 Fuzz 要求

内部 IPC 协议视为**不可信输入**（防同用户恶意进程发畸形包）：

- 固定小头（魔数、版本、负载长度、主实例 PID）；
- **硬上限**：单条消息 ≤ `64 KiB`、参数个数 `argc` ≤ `64`、单个参数 / `working_dir` ≤ `4 KiB`、拒绝嵌入 NUL 的参数字节（除分隔符）、严格整数溢出检查；
- 监听线程单连接读超时 `500 ms`，并发接受上限 `4`，防止慢客户端占死监听；
- 检查 Unix 域套接字目录属主为当前 UID 且权限 `0700`（拒绝符号链接），Windows 管道使用仅当前用户 SID 的安全描述符；
- **必须**配备 `fuzz_single_instance_ipc` 解码器 fuzz 目标并纳入 CI 门禁。

---

## 5. 验证计划

- Host 单测：协议编解码往返、超限/截断/嵌入 NUL/错魔数拒绝、单实例并发启动竞态（仅一个胜出）、第二实例转发后主实例收到 `LNV_EVENT_OPEN_FILES`（含 `working_dir` 与 `from_second_instance == true`）、销毁后干净清理锁文件/套接字。
- `fuzz_single_instance_ipc`：ASan + UBSan 零崩溃。
- 真机/桌面验证（`TR-VAL-01`）：Windows 双击关联文件拉起主窗口并置前、macOS Finder 打开文件（`openFile`）、Linux `.desktop` 启动转发、Android `Intent.ACTION_VIEW` 启动。

---

## 6. 开放问题（交 Claude 审定）

- **OQ-1（归属头文件与 `LnvApp` 集成）**：建议放在 `Lunivect::Platform`（独立 API，供无 `LnvApp` 进程也能使用），同时可选在 `LnvAppDesc` 尾追加 `const LnvSingleInstanceDesc *single_instance` 便捷挂载（见 `RFC-0021`）。是否采纳？
- **OQ-2（转发失败时的退化策略）**：若锁已被持有但主实例正卡死/超时（`LNV_ERR_TIMEOUT`），第二实例应返回 `LNV_ERR_TIMEOUT` 退出还是允许启动兜底新实例？建议返回 `LNV_ERR_TIMEOUT` 并记录错误（避免静默双开抢占独占音频设备或损坏数据库）。
- **OQ-3（macOS 既有 SDL3 事件钩子）**：SDL3 3.4.22 会映射部分 `SDL_EVENT_DROP_FILE` 用于 Finder 打开文件。建议核对并在 Cocoa 层统一转成 `LNV_EVENT_OPEN_FILES` 并去重（避免收到一次打开文件 + 一次假拖放）。
