# RFC-0035 · 跨平台文件系统监视（`LnvFsWatch`）

- **状态**：Draft（2026-12-22，待 Claude 审定）
- **任务**：`T5-OPUS-S`（Opus 参考应用工作包 S）
- **起草**：Neon（2026-12-22）
- **关联文档**：`docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md`、`include/lunivect/core/fs.h`、`include/lunivect/core/event.h`、`include/lunivect/platform.h`、`RFC-0021`

---

## 1. 背景、模块边界与零开销承诺

IDE、代码编辑器、Binary Viewer、媒体库与热重载工具需要监视目录或文件变化（新增、删除、修改、重命名、元数据变化），并在**主线程 / owner 线程**安全地消费去抖与合并后的批次事件，避免轮询和跨线程回调直接触碰 UI 状态。

**模块归属与依赖边约束**：
- **归属**：建议放在 `Lunivect::Platform`（独立实验头 `include/lunivect/fs_watch.h`）或 `Lunivect::Core`（`include/lunivect/core/fs_watch.h`）——详见 **OQ-1**（推荐 **`Lunivect::Core` 的独立实验头**，无需创建窗口/`LnvPlatform` 即可供 CLI、热重载服务器、资源构建器与单元测试复用；或与 `LnvApp` 主循环经 `lnv_platform_wake` 集成）。
- **零新运行时依赖**：全部使用 OS 原生 API（Windows `ReadDirectoryChangesW`、macOS `FSEvents`、Linux `inotify`），不引入第三方监视库。
- **不使用时零开销**：不调用 `lnv_fs_watch_create` 时不启动任何后台线程、不打开任何目录句柄/inotify fd、不增加任何每帧检查开销；未引用符号的程序在 Release 下被链接器回收，零体积增量。

---

## 2. 公共 API（`@stability experimental`）

> 以下声明遵循 `docs/api/01-c-api-conventions.md` 与 `RFC-0021`（尾部可扩展 `size` 字段）。

```c
#ifndef LUNIVECT_FS_WATCH_H
#define LUNIVECT_FS_WATCH_H

#include "lunivect/core/context.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvFsWatch LnvFsWatch;
typedef uint32_t LnvFsWatchId; /* 0 = invalid */

typedef uint32_t LnvFsWatchKind;
#define LNV_FS_WATCH_CREATED   (1u << 0)
#define LNV_FS_WATCH_MODIFIED  (1u << 1)
#define LNV_FS_WATCH_REMOVED   (1u << 2)
#define LNV_FS_WATCH_RENAMED   (1u << 3) /* paired old_path -> path when OS supplies cookie */
#define LNV_FS_WATCH_ATTR      (1u << 4) /* metadata/permission/mtime change */
#define LNV_FS_WATCH_OVERFLOW  (1u << 5) /* OS queue overflowed or dropped; caller MUST rescan */
#define LNV_FS_WATCH_ROOT_GONE (1u << 6) /* watched root directory deleted/unmounted/moved */

typedef uint32_t LnvFsWatchFlags;
#define LNV_FS_WATCH_RECURSIVE     (1u << 0) /* watch subdirectories recursively */
#define LNV_FS_WATCH_IGNORE_HIDDEN (1u << 1) /* best-effort skip dotfiles/hidden entries */
#define LNV_FS_WATCH_FOLLOW_LINKS  (1u << 2) /* reserved; default false (do NOT traverse symlinks) */

#define LNV_FS_WATCH_MAX_ROOTS         64u
#define LNV_FS_WATCH_MAX_QUEUE_EVENTS  4096u
#define LNV_FS_WATCH_DEFAULT_DEBOUNCE_MS 50u

typedef struct LnvFsWatchEvent {
    LnvFsWatchId watch_id;
    LnvFsWatchKind kind;        /* bitmask of LNV_FS_WATCH_* (merged during debounce) */
    uint32_t is_dir;            /* 1 if known to be a directory, 0 if file or unknown */
    const char *path;           /* UTF-8 path with '/' separators; relative to root when possible; NULL for OVERFLOW/ROOT_GONE */
    const char *old_path;       /* non-NULL only for paired LNV_FS_WATCH_RENAMED; borrowed during poll/callback */
    int64_t timestamp_ns;       /* monotonic host timestamp (lnv_time_now_ns) */
} LnvFsWatchEvent;

/**
 * Optional wake callback invoked from the watcher worker thread when pending events become
 * available (e.g. call `lnv_platform_wake(platform)`).
 * SECURITY / DEADLOCK RULE: Must NOT lock UI/owner mutexes or call back into `LnvFsWatch`!
 */
typedef void (*LnvFsWatchWakeFn)(void *user);

typedef struct LnvFsWatchDesc {
    uint32_t size;              /* = sizeof(LnvFsWatchDesc) */
    uint32_t debounce_ms;       /* coalescing window (0 = no debounce, default 50 ms, max 5000 ms) */
    uint32_t max_queue_events;  /* 0 = LNV_FS_WATCH_MAX_QUEUE_EVENTS (64..65536) */
    LnvFsWatchWakeFn wake_fn;   /* optional thread-safe wake notification (called unlocked) */
    void *wake_user;
} LnvFsWatchDesc;

/**
 * Returns default watcher descriptor.
 * @thread any-thread
 * @ownership None.
 * @return Initialized LnvFsWatchDesc value.
 */
LNV_INLINE LnvFsWatchDesc lnv_fs_watch_desc_default(void)
{
    LnvFsWatchDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.debounce_ms = LNV_FS_WATCH_DEFAULT_DEBOUNCE_MS;
    d.max_queue_events = LNV_FS_WATCH_MAX_QUEUE_EVENTS;
    return d;
}

/**
 * Creates a filesystem watcher bound to `ctx`. Lazily starts the background watcher thread
 * only when the first watch root is added via `lnv_fs_watch_add`.
 * @thread owner-thread
 * @ownership Caller owns `*out_watch` and must release it with `lnv_fs_watch_destroy`.
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (on platforms without native watcher),
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_fs_watch_create(LnvContext *ctx, const LnvFsWatchDesc *desc,
                                      LnvFsWatch **out_watch);

/**
 * Stops the background thread, closes all OS handles, and releases all memory (NULL-safe).
 * Guarantees `wake_fn` will never be invoked after this function returns.
 * @thread owner-thread
 * @ownership Consumes `watch`.
 */
LNV_API void lnv_fs_watch_destroy(LnvFsWatch *watch);

/**
 * Starts watching directory `path_utf8`. Rejects non-directory paths or duplicate active roots.
 * Returns `LNV_ERR_LIMIT_EXCEEDED` when more than `LNV_FS_WATCH_MAX_ROOTS` watches are active
 * or OS watch quota (e.g. Linux `fs.inotify.max_user_watches`) is exhausted.
 * @thread owner-thread
 * @ownership Borrows `path_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD, LNV_ERR_IO,
 *         or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_fs_watch_add(LnvFsWatch *watch, const char *path_utf8,
                                   LnvFsWatchFlags flags, LnvFsWatchId *out_id);

/**
 * Stops watching `id` and discards any not-yet-drained events belonging to `id`
 * (idempotent; safe with `id == 0` or already-removed id).
 * @thread owner-thread
 * @ownership None.
 */
LNV_API void lnv_fs_watch_remove(LnvFsWatch *watch, LnvFsWatchId id);

/**
 * Non-blocking drain of coalesced filesystem events whose debounce window has elapsed
 * (or immediately if `debounce_ms == 0` or `LNV_FS_WATCH_OVERFLOW` / `ROOT_GONE` occurred).
 * Writes up to `max_events` entries into `out_events`; string pointers remain valid until the
 * next `lnv_fs_watch_poll` or `lnv_fs_watch_destroy` call.
 * @thread owner-thread
 * @ownership Writes into caller-owned `out_events`; borrows string buffers owned by `watch`.
 * @return LNV_OK (even when `*out_count == 0`), LNV_ERR_WRONG_THREAD, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_fs_watch_poll(LnvFsWatch *watch, LnvFsWatchEvent *out_events,
                                    uint32_t max_events, uint32_t *out_count,
                                    int64_t *out_next_deadline_ns);

LNV_EXTERN_C_END

#endif /* LUNIVECT_FS_WATCH_H */
```

---

## 3. 线程模型、唤醒与生命周期安全

1. **所有权与线程检查**：所有公共 API 均绑定 `ctx` 的 owner 线程（Debug / `LNV_CONTEXT_CHECK_THREAD` 下返回 `LNV_ERR_WRONG_THREAD`），并登记 `lnv_context_object_created/destroyed`。
2. **绝不持锁回调 `wake_fn`**：后台线程先把事件合入有界队列，**释放内部互斥锁后**再调用 `wake_fn(wake_user)`，避免与 `lnv_platform_wake` / SDL 内部锁形成死锁环（汲取 PR `#398` 教训）。
3. **关闭保证**：`lnv_fs_watch_destroy` 先置停止标志、取消 OS 阻塞等待（Windows `CancelIoEx` + 等待 IOCP/OVERLAPPED；Linux 写 `eventfd`/`pipe`；macOS `FSEventStreamStop` + `FSEventStreamInvalidate` + `FSEventStreamRelease`），**`join` 后台线程后**再释放内存，保证返回后零回调、零悬空指针。
4. **队列溢出与自动合并**：
   - 去抖窗口内对同一 `(watch_id, path)` 合并位掩码（如 `CREATED | MODIFIED`）。
   - 队列满或 OS 内核报告溢出（`ERROR_NOTIFY_ENUM_DIR` / `IN_Q_OVERFLOW` / `kFSEventStreamEventFlagMustScanSubDirs`）时，丢弃该 `watch_id` 的普通待消费事件并压入一条高优先级的 `LNV_FS_WATCH_OVERFLOW`（立即绕过去抖，不等 `debounce_ms`），提示调用方全量重扫。
5. **与 `LnvApp` 集成**：应用层将 `wake_fn` 指向 `lnv_platform_wake`，在主循环每帧或收到唤醒后调用 `lnv_fs_watch_poll`；若 `*out_next_deadline_ns != INT64_MAX`，将该截止时间纳入帧/事件等待超时以按时冲刷去抖队列。

---

## 4. 平台后端与明确做不到的地方

| 平台 | 实现方案 | 已知限制 / 做不到的地方 |
| :--- | :--- | :--- |
| **Windows** | `CreateFileW(FILE_FLAG_BACKUP_SEMANTICS \| FILE_FLAG_OVERLAPPED)` + `ReadDirectoryChangesW` + `CancelIoEx`（并等待重叠 I/O 真正完成后才释放缓冲/句柄）+ 独立工作线程 | **网络共享/SMB 的 `nBufferLength` 硬上限 64 KiB（65,536 B）**：超过后 `ReadDirectoryChangesW` 直接失败返回 `ERROR_INVALID_PARAMETER`（Microsoft Learn），因此统一按 ≤ 64 KiB 分配；极端突发写入会报 **`ERROR_NOTIFY_ENUM_DIR`**（必须全量重扫，转为 `OVERFLOW`）。解析 `FILE_NOTIFY_INFORMATION` 必须严格按 `NextEntryOffset`（0 为末项）推进，且 `FileNameLength` 为**字节数且无 `\0` 结尾**。`RENAMED` 依赖 `FILE_ACTION_RENAMED_OLD_NAME (0x4)` / `NEW_NAME (0x5)` 配对（SMB 批处理或高并发下可能被拆散/交错，未配对时退化为 `REMOVED` + `CREATED`）。打开的目录句柄可能阻止父目录重命名/删除。 |
| **macOS** | `FSEvents`（`FSEventStreamCreate` + 独立 `CFRunLoop` / GCD `dispatch_queue_t`，`kFSEventStreamCreateFlagFileEvents \| kFSEventStreamCreateFlagNoDefer`） | `kFSEventStreamCreateFlagFileEvents` 提供文件级事件，但事件量与系统开销高于默认目录级监视（Apple Docs 建议审慎使用）。`latency`（`CFTimeInterval`）控制服务侧聚合等待；`NoDefer` 让空闲后的首个事件立即投递。**`kFSEventStreamEventFlagMustScanSubDirs` 是权威的重扫信号**（`UserDropped` / `KernelDropped` 仅作诊断标志区分用户态/内核态缓冲丢弃；丢弃时路径可能退化为 `"/"`，全部映射为 `LNV_FS_WATCH_OVERFLOW`）。`kFSEventStreamEventFlagItemRenamed` **不提供内核配对 cookie**，跨目录重命名不总是能可靠配对 `old_path`（未配对时退化为 `REMOVED` / `CREATED`）。 |
| **Linux** | `inotify_init1(IN_NONBLOCK \| IN_CLOEXEC)` + `poll()` + 唤醒 `eventfd` | **无原生递归监视**（`inotify_add_watch` 仅监视单目录）：`LNV_FS_WATCH_RECURSIVE` 需用户态遍历子目录逐个加 watch，受 **`/proc/sys/fs/inotify/max_user_watches`** 约束（超限返回 `ENOSPC` → `LNV_ERR_LIMIT_EXCEEDED`；动态新增子目录时超限转为 `OVERFLOW`）。**`IN_Q_OVERFLOW` 的 `wd == -1`**，表示内核队列（`max_queued_events`）溢出且无具体 watch 归属，必须向该 fd 上的所有活跃 `watch_id` 广播 `LNV_FS_WATCH_OVERFLOW`。**`IN_MOVED_FROM` / `IN_MOVED_TO` 的 `cookie` 在多进程并发下不保证原子相邻**（`inotify(7)`），需维护有界短超时待配对表（超时退化为 `REMOVED` / `CREATED`）。**NFS/远端文件系统不支持**：`inotify` 仅观察本地 VFS inode 变更，不会收到远端主机的修改（不静默回退轮询）。子目录新建与 `add_watch` 间存在窄 TOCTOU 窗口（添加后补扫/或发 `OVERFLOW`）。**不跟随符号链接**防环与逃逸。 |
| **Android / iOS / Web** | 无通用桌面目录监视（或权限/沙盒受限） | `lnv_fs_watch_create` / `add` 明确返回 `LNV_ERR_UNSUPPORTED`（绝不伪成功或静默回退轮询）。 |

---

## 5. 安全边界与不可信输入

- 路径按 UTF-8 原样校验（拒绝嵌入 NUL、超长路径 `> 4096B`）；Windows/macOS 统一规范分隔符为 `'/'`。
- **默认不跟随符号链接**（`LNV_FS_WATCH_FOLLOW_LINKS` 暂保留返回 `LNV_ERR_UNSUPPORTED`），防止项目目录内的符号链接循环或将监视范围逃逸到用户主目录/系统目录。
- 队列内存严格受 `max_queue_events`（硬上限 `65536`）与总字符串池上限（如 `4 MiB`）限制，超限折叠为 `LNV_FS_WATCH_OVERFLOW`（不会 OOM）。
- `lnv_fs_watch_add` 时对 OS 提供的路径事件进行边界检查；`rename` 配对失败退化为 `REMOVED(old)` + `CREATED(new)`。

---

## 6. 测试与验证计划

1. **单元测试**（`tests/core/test_fs_watch.c` 或 `tests/platform/`）：
   - 生命周期：创建后未 `add` 不启线程、重复 `remove`、带待决事件 `destroy` 零泄漏（`LnvTrackingAllocator`）；
   - 基本事件：临时目录内创建、修改、重命名、删除文件及子目录（`RECURSIVE`）；
   - 去抖合并：10 ms 内连续写入同一文件 20 次，仅产出少量合并事件，且 `*out_next_deadline_ns` 正确推进；
   - 唤醒安全：`wake_fn` 中调用互斥/唤醒不死锁，且 `destroy` 返回后 `wake_fn` 计数不再增长（TSan 覆盖）；
   - 溢出契约：缩小 `max_queue_events=64` 突发创建 200 文件，验证产出 `LNV_FS_WATCH_OVERFLOW` 且绕过去抖立即返回；
   - 根目录被删除：验证产出 `LNV_FS_WATCH_ROOT_GONE`；
   - 线程检查：`LNV_CONTEXT_CHECK_THREAD` 下异线程调用全部返回 `LNV_ERR_WRONG_THREAD`；
   - 符号链接：目录内符号链接不被递归遍历。
2. **三桌面实测**：Windows（MSVC/Clang）、Linux（WSL/CI ASan+UBSan+TSan）、macOS（CI）。

---

## 7. 开放问题（附建议）

- **OQ-1（模块归属）**：`Lunivect::Core` 还是 `Lunivect::Platform`？
  - **建议 A：`Lunivect::Core`**（独立头文件 `include/lunivect/core/fs_watch.h`），与 `LnvSettings` / `LnvUndoStack` 一致，零平台窗口依赖，便于 CLI/测试直接链接，且 `LnvApp` 可通过 `wake_fn` 无缝接入。
  - 备选 B：`Lunivect::Platform`（与 `lnv_platform_wake` 放一起，但需要引入 `platform.h` 依赖）。
- **OQ-2（单文件监视）**：1.0 是否支持直接传普通文件路径给 `lnv_fs_watch_add`？
  - **建议 A：仅监视目录**（跨平台语义最一致，避免原子保存 `rename` 替换 inode 导致 Linux `inotify` 失联）；单文件场景由应用监视其父目录并按文件名过滤。
  - 备选 B：内部自动转为监视父目录并按文件名过滤（增加路径别名与多重引用计数复杂度）。
- **OQ-3（macOS `FSEvents` 权限/延迟）**：默认 `latency = 0.05 s`（对齐 `debounce_ms`）还是始终设为 `0` 由应用去抖？
  - **建议 A：设为 `min(debounce_ms, 50) / 1000.0`**，兼顾低延迟与内核聚合效率。
