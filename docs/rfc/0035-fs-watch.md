# RFC-0035 · 跨平台文件系统监视（`LnvFsWatch`）

- **状态**：Accepted（2026-12-23，Claude 定案）
- **任务**：`T5-OPUS-S`（Opus 参考应用工作包 S）
- **起草**：Neon（2026-12-22）；定案修订：Neon（2026-12-23，按 Claude 12 条审查决定）
- **关联文档**：`docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md`、`include/lunivect/core/fs.h`、`include/lunivect/core/event.h`、`include/lunivect/platform.h`、`RFC-0021`、`docs/decisions/2026-12-23-T5-OPUS-S-rfc-0035.md`

---

## 1. 背景、模块边界与零开销承诺

IDE、代码编辑器、Binary Viewer、媒体库与热重载工具需要监视目录变化（新增、删除、修改、重命名、元数据变化），并在**主线程 / owner 线程**安全地消费去抖与合并后的批次事件，避免轮询和跨线程回调直接触碰 UI 状态。

**模块归属与依赖边约束**：
- **归属（OQ-1 定案）**：放在 **`Lunivect::Platform`**，独立实验头 **`include/lunivect/fs_watch.h`**，源码 **`src/platform/fs_watch*.c`**。所有公共函数只接受 **`LnvContext *`**，不依赖 `LnvPlatform *` 或窗口系统。原因：macOS `FSEvents` 需要链接 `CoreServices`，不能让仅使用 `Lunivect::Core` 的程序承担额外系统框架依赖。
- **监视范围（OQ-2 定案：A）**：**仅监视目录**。单文件场景由应用监视其父目录并按相对文件名过滤，避免原子保存 `rename` 替换 inode 导致 Linux `inotify` 失联。
- **零新运行时依赖**：全部使用 OS 原生 API（Windows `ReadDirectoryChangesExW` / `ReadDirectoryChangesW`、macOS `FSEvents`、Linux `inotify`），不引入第三方监视库。
- **不使用时零开销**：不调用 `lnv_fs_watch_create` 时不启动任何后台线程、不打开任何目录句柄 / inotify fd、不增加任何每帧检查开销；未引用符号的程序在 Release 下被链接器回收，零体积增量。

---

## 2. 公共 API（`@stability experimental`）

> 以下声明遵循 `docs/api/01-c-api-conventions.md` 与 `RFC-0021`（尾部可扩展 `size` 字段），仅使用 `include/lunivect/core/base.h` 中已有的 `LnvResult` 错误码，不新增错误码。

```c
#ifndef LUNIVECT_FS_WATCH_H
#define LUNIVECT_FS_WATCH_H

#include "lunivect/core/context.h"

#include <string.h>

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
/* Symlinks are never followed; unknown flag bits return LNV_ERR_INVALID_ARGUMENT. */

#define LNV_FS_WATCH_MAX_ROOTS           64u
#define LNV_FS_WATCH_MAX_QUEUE_EVENTS    4096u
#define LNV_FS_WATCH_DEFAULT_DEBOUNCE_MS 50u
#define LNV_FS_WATCH_MAX_DEBOUNCE_MS     5000u

typedef struct LnvFsWatchEvent {
    LnvFsWatchId watch_id;
    LnvFsWatchKind kind;        /* bitmask of LNV_FS_WATCH_* (merged during debounce) */
    uint32_t is_dir;            /* 1 if known to be a directory, 0 if file or unknown */
    const char *path;           /* UTF-8 path relative to root with '/' separators; NULL for OVERFLOW/ROOT_GONE */
    const char *old_path;       /* non-NULL only for paired LNV_FS_WATCH_RENAMED; borrowed during poll */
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
 * Creates a filesystem watcher bound to `ctx`. Uses at most one background worker thread
 * shared across all roots, lazily started when the first root is added via `lnv_fs_watch_add`.
 * @thread owner-thread
 * @ownership Caller owns `*out_watch` and must release it with `lnv_fs_watch_destroy`.
 * @return LNV_OK, LNV_ERR_UNSUPPORTED (on platforms without native watcher such as Android/iOS),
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
 * Starts watching directory `path_utf8`. Rejects non-directory paths, unknown flag bits,
 * and duplicate active roots. Returns `LNV_ERR_LIMIT_EXCEEDED` when more than
 * `LNV_FS_WATCH_MAX_ROOTS` watches are active or OS watch quota is exhausted.
 * @thread owner-thread
 * @ownership Borrows `path_utf8`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
 *         LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_API LnvResult lnv_fs_watch_add(LnvFsWatch *watch, const char *path_utf8,
                                   LnvFsWatchFlags flags, LnvFsWatchId *out_id);

/**
 * Stops watching `id` and discards any not-yet-drained events belonging to `id`
 * (idempotent; safe with `id == 0`, already-removed id, or after `LNV_FS_WATCH_ROOT_GONE`).
 * @thread owner-thread
 * @ownership None.
 */
LNV_API void lnv_fs_watch_remove(LnvFsWatch *watch, LnvFsWatchId id);

/**
 * Non-blocking drain of coalesced filesystem events whose debounce window has elapsed
 * (or immediately if `debounce_ms == 0` or `LNV_FS_WATCH_OVERFLOW` / `ROOT_GONE` occurred).
 * Writes up to `max_events` entries into `out_events`; string pointers remain valid until the
 * next `lnv_fs_watch_poll` or `lnv_fs_watch_destroy` call.
 * If `out_next_deadline_ns` is non-NULL, receives the monotonic deadline for the earliest
 * remaining debounced event (`INT64_MAX` if none).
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

## 3. 事件语义、线程模型、唤醒与生命周期安全

1. **所有权与线程检查**：所有公共 API 均绑定 `ctx` 的 owner 线程（Debug / `LNV_CONTEXT_CHECK_THREAD` 下返回 `LNV_ERR_WRONG_THREAD`），并登记 `lnv_context_object_created/destroyed`。
2. **每 watcher 单后台线程、空闲零唤醒**：
   - 每个 `LnvFsWatch` 最多启动**一个**后台线程管理全部根监视；首次 `add` 时懒启动。
   - 空闲无待处理事件时，后台线程完全阻塞在 OS 等待原语中（Windows `GetQueuedCompletionStatus(..., INFINITE)`、Linux `poll(..., -1)`、macOS `CFRunLoopRun()`），**不做任何周期性轮询唤醒**。
   - 去抖到期时刻通过 `lnv_fs_watch_poll` 的 `out_next_deadline_ns` 返回给主循环；若需要唤醒空闲宿主，工作线程仅在有事件就绪（含 `OVERFLOW` / `ROOT_GONE`）或去抖到期时唤醒一次。
3. **绝不持锁回调 `wake_fn`**：后台线程先把事件合入有界队列，**释放内部互斥锁后**再调用 `wake_fn(wake_user)`，避免与 `lnv_platform_wake` / SDL 内部锁形成死锁环（汲取 PR `#398` 教训）。
4. **关闭保证**：`lnv_fs_watch_destroy` 先置停止标志、取消 OS 阻塞等待（Windows `PostQueuedCompletionStatus` + `CancelIoEx` 并等待全部 `OVERLAPPED` 真正完成后释放缓冲/句柄；Linux 写 `eventfd`；macOS `CFRunLoopStop` 后 `FSEventStreamStop`/`Invalidate`/`Release`），**`join` 后台线程后**再释放内存，保证返回后零回调、零悬空指针。
5. **当前状态语义与去抖合并**：
   - **事件描述当前状态**：在同一去抖/合并窗口内对同一 `(watch_id, path)`：
     - `CREATED` 后接 `REMOVED` → 抵消丢弃；
     - `REMOVED` 后接 `CREATED` → 合并为 `MODIFIED`；
     - `CREATED` 后接 `MODIFIED` → 保持 `CREATED`；
     - `MODIFIED` 后接 `REMOVED` → 收敛为 `REMOVED`；
     - 编辑器安全保存（`CREATED(tmp)` + `RENAMED(tmp -> target)`）→ 丢弃 `tmp`，对 `target` 产出 `MODIFIED`（若 `target` 本身不在窗口中新增/删除）；
     - 连续 `MODIFIED` 合并为单条 `MODIFIED`。
   - **目录不报 `MODIFIED`**：三个平台统一剥离目录条目的 `LNV_FS_WATCH_MODIFIED` 位（剥离后若无其他位则丢弃该事件），并在 Windows 上过滤父目录的 `MODIFIED` 噪声。
   - **队列溢出与自动合并**：预分配每根 `overflow_pending` 与 `root_gone_pending` 标志位，即使在彻底 OOM（0 字节可分配）或队列满、OS 内核报告溢出时，也能丢弃该 `watch_id` 的普通待消费事件并无分配地投递 `LNV_FS_WATCH_OVERFLOW`（立即绕过去抖）。
6. **根目录失效（`LNV_FS_WATCH_ROOT_GONE`）**：
   - 根目录被删除、卸载、断开连接或监视句柄出现不可恢复错误时，向该 `watch_id` 恰好投递一次 `LNV_FS_WATCH_ROOT_GONE`（绕过去抖）。
   - 之后该 `watch_id` 视为失效（不再产出新事件），但调用 `lnv_fs_watch_remove(w, id)` 保持安全幂等。
7. **与 `LnvApp` 集成**：应用层将 `wake_fn` 指向 `lnv_platform_wake`，在主循环每帧或收到唤醒后调用 `lnv_fs_watch_poll`；若 `*out_next_deadline_ns != INT64_MAX`，将该截止时间纳入帧/事件等待超时以按时冲刷去抖队列。

---

## 4. 平台后端与明确做不到的地方

| 平台 | 实现方案 | 已知限制 / 做不到的地方 |
| :--- | :--- | :--- |
| **Windows** | 单 IOCP 管理全部根；`CreateFileW(FILE_FLAG_BACKUP_SEMANTICS \| FILE_FLAG_OVERLAPPED)` + 运行时 `GetProcAddress` 查找 **`ReadDirectoryChangesExW`**（`ReadDirectoryNotifyExtendedInformation` / `FILE_NOTIFY_EXTENDED_INFORMATION` 直接获得 `FileAttributes` 判断 `is_dir`），不可用或文件系统不支持时自动回退 **`ReadDirectoryChangesW`**；`CancelIoEx` 并等待全部在途 `OVERLAPPED` 完成后再释放 | **SMB/网络共享的 `nBufferLength` 硬上限 64 KiB（65,536 B）**：统一按 64 KiB 分配；极端突发写入会报 **`ERROR_NOTIFY_ENUM_DIR`**（转为 `OVERFLOW`）。`FileNameLength` 为字节数且无 `\0` 结尾。长路径遵循 `src/core/fs.c` 的 `\\?\`（UNC 为 `\\?\UNC\`）约定。**非法 UTF-16 文件名（孤立代理项）**：跳过该单条记录并投递 `OVERFLOW`。`RENAMED` 依赖 `OLD_NAME` / `NEW_NAME` 配对，高并发或 SMB 下可能拆散（退化为 `REMOVED` + `CREATED`）。打开的目录句柄可能阻止父目录重命名/删除。 |
| **macOS** | `FSEvents`（`kFSEventStreamCreateFlagFileEvents \| kFSEventStreamCreateFlagNoDefer`，**`latency = min(debounce_ms, 50) / 1000.0`**，OQ-3 定案 A）+ 专用 `CFRunLoop` 线程 | 当累计标志位同时包含 created 与 removed 等组合时，调用 `lstat` 核实当前存在性以还原当前状态。`kFSEventStreamEventFlagMustScanSubDirs`（及 `UserDropped` / `KernelDropped`）映射为 `LNV_FS_WATCH_OVERFLOW`。`RootChanged` 映射为 `LNV_FS_WATCH_ROOT_GONE`。不跟随符号链接。无内核 rename cookie，未配对时退化为 `REMOVED` / `CREATED`。**注**：当前开发环境无 macOS 真机，运行时待 CI 验证。 |
| **Linux** | `inotify_init1(IN_NONBLOCK \| IN_CLOEXEC)` + `poll()` + 唤醒 `eventfd` + 单后台线程 | **无原生递归监视**：`LNV_FS_WATCH_RECURSIVE` 由用户态遍历子目录逐个加 watch（永不跟随符号链接），受 `fs.inotify.max_user_watches` 约束（初始 `add` 超限返回 `LNV_ERR_LIMIT_EXCEEDED`；动态新增子目录超限转为 `OVERFLOW`）。**新增子目录补扫**：为新建子目录添加 watch 后补扫其内容并作为 `CREATED` 投递（经去抖合并去重）。**子目录重命名**：同步更新该子目录及其所有后代 watch 的路径表。**`IN_Q_OVERFLOW`（`wd == -1`）** 向全部活跃 `watch_id` 广播 `OVERFLOW`。`IN_IGNORED` / `IN_DELETE_SELF` / `IN_UNMOUNT` 对根目录产生 `ROOT_GONE`。**`IN_MOVED_FROM` / `IN_MOVED_TO`** 通过有界 `cookie` 配对表配对，超时退化为 `REMOVED` / `CREATED`。NFS 等远端文件系统不支持 `inotify`。 |
| **Android / iOS / Web** | 无通用桌面目录监视（或权限/沙盒受限） | `lnv_fs_watch_create` 明确返回 `LNV_ERR_UNSUPPORTED`（绝不伪成功或静默回退轮询）。 |

---

## 5. 安全边界与不可信输入

- 路径统一为相对根目录的 UTF-8 路径，分隔符统一为 `'/'`；拒绝嵌入 NUL、非法 UTF-8、超长路径（`> 4096B`）。
- **永不跟随符号链接**（已删除 `LNV_FS_WATCH_FOLLOW_LINKS`；任何未知标志位均返回 `LNV_ERR_INVALID_ARGUMENT`）。
- Windows 非法 UTF-16 文件名跳过单条记录并投递 `OVERFLOW`（不崩溃、不产出损坏 UTF-8）。
- 队列内存严格受 `max_queue_events`（`64..65536`）与字符串池上限（`4 MiB`）限制，超限或 OOM 时折叠为 `LNV_FS_WATCH_OVERFLOW`（预分配标志位，不依赖堆分配）。

---

## 6. 测试与验证计划

测试套件 `tests/platform/test_fs_watch.c`（注册为 `platform.fswatch.`）：
1. **生命周期**：创建后未 `add` 不启线程、重复 `remove`、`ROOT_GONE` 后 `remove` 幂等、带待决事件 `destroy` 零泄漏（`LnvTrackingAllocator`）、非法标志位/非目录/重复根错误码；
2. **基本事件与当前状态语义**：创建、修改、重命名、删除文件及递归子目录；目录不报 `MODIFIED`；去抖窗口内 `created→deleted` 抵消、`deleted→created` 变 `MODIFIED`；
3. **去抖合并与截止时间**：10 ms 内连续写入同一文件 20 次合并收敛，`*out_next_deadline_ns` 正确推进；
4. **编辑器安全保存**：写临时文件后重命名覆盖目标文件，只产出目标文件的变更事件（无临时文件残留事件）；
5. **海量文件与随机压力**：
   - 创建 2000 文件、重命名 500、删除 2000，按收到事件维护清单并与真实磁盘核对（`OVERFLOW` 时重扫）；分别在 `debounce_ms = 0 / 50 / 500` 下运行；
   - 固定种子 30 秒随机操作（创建/修改/删除/重命名/移动子目录），核对清单与磁盘一致；
6. **空闲零唤醒**：空闲 2 秒，后台线程唤醒计数保持为 `0`；
7. **并发销毁与唤醒安全**：`destroy` 与高频传入事件并发执行 200 次；`wake_fn` 持锁/唤醒不死锁，`destroy` 返回后不再调用 `wake_fn`；
8. **OOM 故障注入**：逐个失败分配点，不崩溃、无泄漏，被丢弃事件必须产生 `LNV_FS_WATCH_OVERFLOW`；
9. **溢出与根目录删除**：缩小 `max_queue_events=64` 突发创建 200 文件立即返回 `OVERFLOW`；删除根目录产出一次 `ROOT_GONE`；
10. **线程检查与符号链接**：`LNV_CONTEXT_CHECK_THREAD` 下异线程调用全部返回 `LNV_ERR_WRONG_THREAD`；目录内符号链接不被递归遍历。
11. **多平台验证**：Windows（MSVC/Clang）、Linux（WSL `Lunivect-CI` ASan+UBSan 与 TSan）、macOS（CI 编译与运行；本机未在 macOS 上测试）。

---

## 7. 决策记录（已定案）

- **OQ-1（模块归属）**：定案 **`Lunivect::Platform`**（`include/lunivect/fs_watch.h`、`src/platform/fs_watch*.c`），函数仅接收 `LnvContext *`。
- **OQ-2（单文件监视）**：定案 **A（仅监视目录）**。
- **OQ-3（macOS `FSEvents` 延迟）**：定案 **A（`latency = min(debounce_ms, 50) / 1000.0`）**。
- 其余 9 条决定见 [docs/decisions/2026-12-23-T5-OPUS-S-rfc-0035.md](../decisions/2026-12-23-T5-OPUS-S-rfc-0035.md)。
