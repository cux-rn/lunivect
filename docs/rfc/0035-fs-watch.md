# RFC-0035 · 跨平台文件系统监视（`LnvFsWatch`）

- **状态**：Accepted（2026-12-23，Claude 定案）
- **任务**：`T5-OPUS-S`（Opus 参考应用工作包 S）
- **起草**：Neon（2026-12-22）；定案修订：Neon（2026-12-23，按 Claude 12 条审查决定）；§3.5、§4、§5、§6 修订：Claude（2026-12-23，PR #440 的独立审查，见 `docs/decisions/2026-12-23-T5-OPUS-S-fs-watch-merging.md`）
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

> 以下声明遵循 `docs/api/01-c-api-conventions.md` 与 `RFC-0021`（尾部可扩展 `size` 字段），仅使用 `include/lunivect/core/base.h` 中已有的 `LnvResult` 错误码，不新增错误码。应用怎样按事件更新自己的列表（收到哪种事件做什么、各系统有什么不同），写在头文件开头的说明里，那是约定的正文。

```c
#ifndef LUNIVECT_FS_WATCH_H
#define LUNIVECT_FS_WATCH_H

#include "lunivect/core/context.h"

#include <string.h>

LNV_EXTERN_C_BEGIN

typedef struct LnvFsWatch LnvFsWatch;
typedef uint32_t LnvFsWatchId; /* 0 = invalid */

typedef uint32_t LnvFsWatchKind;
#define LNV_FS_WATCH_CREATED   (1u << 0) /* exists now (perhaps not for the first time); read it */
#define LNV_FS_WATCH_MODIFIED  (1u << 1) /* contents of a file changed; never set for directories */
#define LNV_FS_WATCH_REMOVED   (1u << 2) /* gone, with everything below; the path can be unknown to the caller */
#define LNV_FS_WATCH_RENAMED   (1u << 3) /* old_path -> path, with everything below; replaces what was at path */
#define LNV_FS_WATCH_ATTR      (1u << 4) /* metadata/permission/mtime change */
#define LNV_FS_WATCH_OVERFLOW  (1u << 5) /* events were lost or their order is unknown; caller MUST rescan */
#define LNV_FS_WATCH_ROOT_GONE (1u << 6) /* watched root directory deleted/unmounted/moved */

typedef uint32_t LnvFsWatchFlags;
#define LNV_FS_WATCH_RECURSIVE     (1u << 0) /* watch subdirectories recursively */
#define LNV_FS_WATCH_IGNORE_HIDDEN (1u << 1) /* best-effort skip dotfiles/hidden entries */

#define LNV_FS_WATCH_MAX_ROOTS           64u
#define LNV_FS_WATCH_MAX_QUEUE_EVENTS    4096u
#define LNV_FS_WATCH_DEFAULT_DEBOUNCE_MS 50u
#define LNV_FS_WATCH_MAX_DEBOUNCE_MS     5000u

typedef struct LnvFsWatchEvent {
    LnvFsWatchId watch_id;
    LnvFsWatchKind kind;        /* bitmask of LNV_FS_WATCH_* (merged during debounce) */
    uint32_t is_dir;            /* 1 if known to be a directory, 0 if file or unknown (REMOVED, RENAMED) */
    const char *path;           /* UTF-8 path relative to root with '/' separators; NULL for OVERFLOW/ROOT_GONE */
    const char *old_path;       /* non-NULL only for paired LNV_FS_WATCH_RENAMED; borrowed during poll */
    int64_t timestamp_ns;       /* monotonic host timestamp (lnv_time_now_ns) */
} LnvFsWatchEvent;

/**
 * Optional wake callback invoked from the watcher worker thread when pending events become
 * available (e.g. call `lnv_platform_wake(platform)`). It is not called again before the application calls
 * `lnv_fs_watch_poll`; events that poll leaves behind cause one more call when they are due.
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
 * Read the folder after this call, not before, so that no change is missed. On Linux the call visits every
 * subdirectory (RECURSIVE), so it takes as long as listing them.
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
 * remaining debounced event (`INT64_MAX` if none; 0 if more events are ready now).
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
   - 去抖到期时刻通过 `lnv_fs_watch_poll` 的 `out_next_deadline_ns` 返回给主循环；若需要唤醒空闲宿主，工作线程仅在有事件就绪（含 `OVERFLOW` / `ROOT_GONE`）或去抖到期时唤醒一次。**唤醒过一次之后，应用调用 `lnv_fs_watch_poll` 之前不再唤醒**；`poll` 之后还有没取走或没到期的事件，到期时再唤醒一次。
   - **不持锁做磁盘操作**：列目录、打开目录都在锁外进行，应用的 `poll` 不会等磁盘。
3. **绝不持锁回调 `wake_fn`**：后台线程先把事件合入有界队列，**释放内部互斥锁后**再调用 `wake_fn(wake_user)`，避免与 `lnv_platform_wake` / SDL 内部锁形成死锁环（汲取 PR `#398` 教训）。
4. **关闭保证**：`lnv_fs_watch_destroy` 先置停止标志、取消 OS 阻塞等待（Windows `PostQueuedCompletionStatus` + `CancelIoEx` 并等待全部 `OVERLAPPED` 真正完成后释放缓冲/句柄；Linux 写 `eventfd`；macOS `CFRunLoopStop` 后 `FSEventStreamStop`/`Invalidate`/`Release`），**`join` 后台线程后**再释放内存，保证返回后零回调、零悬空指针。
5. **当前状态语义与去抖合并**：

   队列是一个只在末尾追加的日志，按发生的顺序交给应用。每个路径最多有一条“活的”条目，后来的变化只能并进这一条；其余条目“定死”，内容和位置都不再变。**条目从不前移，改名从不互相合并。** 应用照顺序执行，结果就和磁盘一致。

   | 路径上已有的活条目 | 新来 `CREATED` / `MODIFIED` / `ATTR` | 新来 `REMOVED` | 被改名走（它是 `old_path`） |
   | :--- | :--- | :--- | :--- |
   | 没有 | 追加 | 追加 | 追加 `RENAMED` |
   | `CREATED`（可带 `MODIFIED` / `ATTR`） | 并入（`MODIFIED` 不带上：`CREATED` 已经表示“读它”） | 变成 `REMOVED` | 文件：这条变成 `REMOVED`，对新路径按 `MODIFIED` 处理；目录：定死，追加 `RENAMED` |
   | `MODIFIED` / `ATTR` | 并入 | 变成 `REMOVED` | 删掉这条，`MODIFIED` / `ATTR` 带到 `RENAMED` 上 |
   | `REMOVED`（两边都是文件） | 变成 `MODIFIED` | 不变 | 不会发生 |
   | `REMOVED`（有一边是目录，或类型不明） | 定死，追加新的一条 | 不变 | 不会发生 |
   | `RENAMED`（它是新路径） | 并入（`RENAMED \| MODIFIED`） | 定死，追加 `REMOVED` | 定死，追加 `RENAMED`，`MODIFIED` 带过去 |

   - **`CREATED` 后接 `REMOVED` 得到一条 `REMOVED`**，不抵消：应用扫描文件夹时可能已经看到过它。应用收到自己不认识的路径的 `REMOVED`，忽略即可；同一路径可能收到两次 `CREATED`，按“现在存在，重新读”处理。
   - 目录的 `REMOVED` 清掉队列里它下面的条目。目录改名时，它下面还没送出的内容变化移到新路径下面、排到 `RENAMED` 之后。
   - 改名盖掉的目标：`RENAMED` 本身就表示“原来在 `path` 的东西被换掉了”；目标是待发的“目录 `REMOVED`”时，那条定死，不会丢。
   - 编辑器安全保存（写 `tmp`，`tmp` 改名成 `target`）→ `target` 得到 `MODIFIED`；可以多出 `REMOVED(tmp)`，不会有 `CREATED(tmp)`。
   - **刚送出的内容**：应用取走 `CREATED` / `MODIFIED` 之后去读文件，而文件可能已经被改名。在监视器确认系统队列已经读空之前，这样的路径如果改名，`RENAMED` 会带上 `MODIFIED`，应用按新路径再读一次。
   - **应用重扫期间**：`add` 或 `OVERFLOW` 之后、下一次 `poll` 之前，应用正在自己列文件夹，不知道它看到的是改名前还是改名后；这段时间的改名按 `REMOVED` + `CREATED` / `MODIFIED` 报。
   - **顺序拿不准时**（改名的两半没有配上、内核丢了事件、同一个目录在两个地方出现）发 `REMOVED` + `CREATED` 或 `OVERFLOW`，不猜。
   - **去抖**：一条的到期时间是它第一次出现的时间加 `debounce_ms`，不随后来的变化推迟；`poll` 只从最前面取，不会跳过没到期的去取后面的。
   - **新目录由监视器列出**：三个平台一致，目录新出现或整个移进来时，先加上监视，再把里面的内容逐个报 `CREATED`（先目录，后内容），应用不用自己枚举。受队列上限约束，装不下就发 `OVERFLOW`。
   - **目录不报 `MODIFIED`**：三个平台统一剥离目录条目的 `LNV_FS_WATCH_MODIFIED` 位（剥离后若无其他位则丢弃该事件），并在 Windows 上过滤父目录的 `MODIFIED` 噪声。
   - **队列溢出与自动合并**：预分配每根 `overflow_pending` 与 `root_gone_pending` 标志位，即使在彻底 OOM（0 字节可分配）或队列满、OS 内核报告溢出时，也能丢弃该 `watch_id` 的普通待消费事件并无分配地投递 `LNV_FS_WATCH_OVERFLOW`（立即绕过去抖）。`poll` 自己不会返回内存不足。溢出之后监视本身完整恢复（Linux 重建监视树，Windows 重新提交读取）。
6. **根目录失效（`LNV_FS_WATCH_ROOT_GONE`）**：
   - 根目录被删除、卸载、断开连接或监视句柄出现不可恢复错误时，向该 `watch_id` 恰好投递一次 `LNV_FS_WATCH_ROOT_GONE`（绕过去抖）。
   - 之后该 `watch_id` 视为失效（不再产出新事件），但在 `remove` 之前仍占一个槽位；调用 `lnv_fs_watch_remove(w, id)` 保持安全幂等。
7. **与 `LnvApp` 集成**：应用层将 `wake_fn` 指向 `lnv_platform_wake`，在主循环每帧或收到唤醒后调用 `lnv_fs_watch_poll`；若 `*out_next_deadline_ns != INT64_MAX`，将该截止时间纳入帧/事件等待超时以按时冲刷去抖队列。

---

## 4. 平台后端与明确做不到的地方

| 平台 | 实现方案 | 已知限制 / 做不到的地方 |
| :--- | :--- | :--- |
| **Windows** | 单 IOCP 管理全部根；`CreateFileW(FILE_FLAG_BACKUP_SEMANTICS \| FILE_FLAG_OVERLAPPED)` + 运行时 `GetProcAddress` 查找 **`ReadDirectoryChangesExW`**（`ReadDirectoryNotifyExtendedInformation` / `FILE_NOTIFY_EXTENDED_INFORMATION` 直接获得 `FileAttributes` 判断 `is_dir`），不可用或文件系统不支持时自动回退 **`ReadDirectoryChangesW`**；`CancelIoEx` 并等待全部在途 `OVERLAPPED` 完成后再释放 | **SMB/网络共享的 `nBufferLength` 硬上限 64 KiB（65,536 B）**：统一按 64 KiB 分配；极端突发写入会报 **`ERROR_NOTIFY_ENUM_DIR`**（转为 `OVERFLOW`）。`FileNameLength` 为字节数且无 `\0` 结尾。长路径加 `\\?\`（UNC 为 `\\?\UNC\`）前缀，由 `src/core/os_path.c` 转换，与 `fs.c`、设置存储等共用（2026-12-24 更正：原来写的是遵循 `fs.c` 的约定，但 `fs.c` 当时没有处理长路径，见 `KI-2050`）。**非法 UTF-16 文件名（孤立代理项）**：跳过，不发 `OVERFLOW`（见 §5）。**新目录**：记进待列表，系统队列读空、并且 20 ms 没有新事件之后才列（列目录要打开它，别的程序紧接着的改名会失败）；列目录不进入重解析点（符号链接、目录联接）。列不了但还在的目录（别的程序独占，或没有权限）一直再试：先每 50 ms 一次共 20 次，然后隔 2、4、8……最长 64 秒；这是空闲时唯一的定时唤醒，目录列出来或不在了就停。列之前里面的变化照样报，所以条目可能比它所在的子目录先到；这时给那个子目录改名报 `REMOVED` + `CREATED`，因为应用还不认识旧名字。**根被改名或移走**：系统不通知，每收到一批变化时用 `GetFinalPathNameByHandleW` 核对，变了就发一次 `ROOT_GONE` 并停下；里面没有变化时不会知道。**没有 `ReadDirectoryChangesExW` 时**事件不带类型，类型一律当作未知，赶上之后再查。隐藏属性只看条目自己，不看它的上级（以点开头的名字对下面全部有效）。`RENAMED` 依赖 `OLD_NAME` / `NEW_NAME` 配对，高并发或 SMB 下可能拆散（退化为 `REMOVED` + `CREATED`）。监视期间根的**上级**文件夹不能改名（根自己可以改名、删除）。 |
| **macOS** | `FSEvents`（`kFSEventStreamCreateFlagFileEvents \| kFSEventStreamCreateFlagWatchRoot \| kFSEventStreamCreateFlagNoDefer`，**`latency = min(debounce_ms, 50) / 1000.0`**，OQ-3 定案 A）+ 专用 `CFRunLoop` 线程 | 事件只有路径和会累积的标志位，没有先后，也没有改名的另一半。所以标志位只说明“去看哪里”，报告的是 `lstat` 现在看到的：不在了报 `REMOVED`；目录可能换过就报 `REMOVED` + `CREATED` 并列出内容；**没有 `RENAMED`**。刚建的文件的“新建”标志会留一会儿，所以改内容时可能同时带 `CREATED`。不区分大小写的卷上用 `getattrlist` 核对实际的拼写；挂载点除外（`ATTR_DIR_MOUNTSTATUS`），它报的是卷名，和目录名可以不同。`kFSEventStreamEventFlagMustScanSubDirs`（及 `UserDropped` / `KernelDropped`）映射为 `LNV_FS_WATCH_OVERFLOW`。`RootChanged` / `Unmount` 时比较根的设备号和 inode：不再是原来那个目录就发 `ROOT_GONE`，否则发 `OVERFLOW`。不跟随符号链接。 |
| **Linux** | **每个根一个** `inotify_init1(IN_NONBLOCK \| IN_CLOEXEC)` + `poll()` + 唤醒 `eventfd` + 单后台线程 | **无原生递归监视**：`LNV_FS_WATCH_RECURSIVE` 由用户态遍历子目录逐个加 watch（永不跟随符号链接），受 `fs.inotify.max_user_watches` 约束（初始 `add` 超限返回 `LNV_ERR_LIMIT_EXCEEDED`；动态新增子目录超限转为 `OVERFLOW`，新目录没有监视，见 KI-368）。每个根一个 inotify 实例，受 `fs.inotify.max_user_instances`（常见默认 128）约束；这样互相嵌套的根互不影响。没有读权限的子目录跳过。监视的目录是一棵树，目录改名只改它在树里的位置，路径现算；但这一支里刚列过目录，或者列目录时发现里面的某个目录已经到了别处，就不能整棵搬，改报 `REMOVED` + `CREATED` 并重新列。发现的那个目录换成新的监视之后要再列一遍，因为换之前的变化只有旧监视知道。刚列过的空目录被另一个目录盖掉时，用 `inotify_add_watch` 返回的监视号判断路径上还是不是原来那个（旧目录被别的程序开着时，系统不通知它没了）。**文件的 `RENAMED` 总带 `MODIFIED`**：内核会把紧挨着的同名 `IN_MOVED_TO` 合成一条（KI-370），而且应用可能还没听说过旧名字。**两个名字对调**（`RENAME_EXCHANGE`）看起来是改过去又改回来，认出来就重建并发 `OVERFLOW`。**没有权限**的目录跳过；它自己或任何一级上级的权限变了，就把下面所有没有监视的目录再试一遍。返回 `EIO`、`ENOTCONN` 的子目录（断开的 FUSE 挂载）同样跳过。**`IN_MOVED_FROM`** 只等紧接着的下一条事件（系统队列空时最多等 50 ms）来配对，配不上就先落成 `REMOVED`，不会排到后来的事件后面。**`IN_Q_OVERFLOW`**（以及内存不足）：发 `OVERFLOW`，撤掉这个根的全部监视，等旧实例关闭、监视数还回来之后重新建立，建完再发一次；中间无论失败几次都不再发。`IN_IGNORED` / `IN_DELETE_SELF` / `IN_MOVE_SELF` / `IN_UNMOUNT` 对根目录产生 `ROOT_GONE`。根的上级被改名、根被删除但还被别的程序开着、监视中挂载卷，这三种系统不给事件（KI-371）。NFS 等远端文件系统不支持 `inotify` |
| **Android / iOS / Web** | 无通用桌面目录监视（或权限/沙盒受限） | `lnv_fs_watch_create` 明确返回 `LNV_ERR_UNSUPPORTED`（绝不伪成功或静默回退轮询）。 |

---

## 5. 安全边界与不可信输入

- 路径统一为相对根目录的 UTF-8 路径，分隔符统一为 `'/'`；拒绝嵌入 NUL、非法 UTF-8、超长路径（`> 4096B`）。
- **名字不是合法 UTF-8（Windows：不是合法 UTF-16）的条目跳过，不报告，也不发 `OVERFLOW`**（否则每写一次这种文件就要重扫一次）；每个监视器只记一条警告日志。
- **永不跟随符号链接**（已删除 `LNV_FS_WATCH_FOLLOW_LINKS`；任何未知标志位均返回 `LNV_ERR_INVALID_ARGUMENT`）。
- 队列内存严格受 `max_queue_events`（`64..65536`）与字符串池上限（`4 MiB`）限制，超限或 OOM 时折叠为 `LNV_FS_WATCH_OVERFLOW`（预分配标志位，不依赖堆分配）。

---

## 6. 测试与验证计划

测试套件 `tests/platform/test_fs_watch.c`（注册为 `platform.fswatch.`）和 `tests/platform/fsw_model.h`。核心是一个**参照应用**（`FswApp_`）：只按头文件说的办法用事件更新自己的列表，再和磁盘（或模型文件系统）比较。

1. **合并逻辑**（直接调内部函数，时间是传进去的，不靠运气）：§3.5 表里的每一格、去抖与截止时间、唤醒次数、`remove` 丢弃、逐个失败的内存分配；
2. **模型检查** `queue_model` 与 fuzz 目标 `fs_watch_queue`：任意一串文件操作在模型文件系统里执行，事件晚到，应用穿插取事件和读文件，最后两边必须一致；四种变体（去抖、小队列、`IGNORE_HIDDEN`、像 Windows 那样带或不带类型）；
3. **真实文件夹的脚本用例**：文件、目录、目录内容、`IGNORE_HIDDEN`、非递归、安全保存、嵌套的根、符号链接、根被删除 / 改名；每个脚本在去抖 0 / 20 ms 和“线程被拖住、事件一次到齐”三种情况下各跑一遍；
4. **随机对照** `random_ops`：真实文件夹，15 种操作，固定种子，去抖 0 / 10 / 50 ms，比较应用与磁盘，并检查每个目录仍然被监视；`OVERFLOW` 的段按重扫后比较。`random_ops_while_listing`：同样比较，但由后台线程自己在每次列目录之前、读名字之前和读完名字之后搬动目录，机器再快也能碰到“磁盘已经和待处理的事件不一样”的情形；
5. **海量文件**：2000 个文件新建、改名、删除，去抖 0 / 50 / 500 ms；
6. **系统这一侧**：内核队列溢出后监视完整恢复、监视数用完、句柄全部归还、没有权限的子目录、很深的目录（Linux）；丢失事件的两种完成方式、投递失败、手工拼的记录、长路径、没有 `ReadDirectoryChangesExW`（Windows）；名字和目录不同的卷挂载、卸载（macOS，用 `hdiutil` 的磁盘映像）；
7. **空闲零唤醒**、**唤醒不漏也不重复**、**并发销毁**、**内存不足**（真实文件夹，逐个失败分配点）、**线程检查**；
8. **多平台验证**：Windows（MSVC）、Linux（WSL `Lunivect-CI`，ASan+UBSan 与 TSan）、macOS（CI 编译与运行）。等待条件满足的用例上限 10 秒，没有靠时间碰运气的断言。

---

## 7. 决策记录（已定案）

- **OQ-1（模块归属）**：定案 **`Lunivect::Platform`**（`include/lunivect/fs_watch.h`、`src/platform/fs_watch*.c`），函数仅接收 `LnvContext *`。
- **OQ-2（单文件监视）**：定案 **A（仅监视目录）**。
- **OQ-3（macOS `FSEvents` 延迟）**：定案 **A（`latency = min(debounce_ms, 50) / 1000.0`）**。
- 其余 9 条决定见 [docs/decisions/2026-12-23-T5-OPUS-S-rfc-0035.md](../decisions/2026-12-23-T5-OPUS-S-rfc-0035.md)。
- 独立审查后的 8 条决定（`CREATED`+`REMOVED` 不抵消、三个平台都由监视器列出新目录、每个根一个 inotify、非法名字跳过等）见 [docs/decisions/2026-12-23-T5-OPUS-S-fs-watch-merging.md](../decisions/2026-12-23-T5-OPUS-S-fs-watch-merging.md)；与上面那份第 7、12 条不一致的地方以这一份为准。
