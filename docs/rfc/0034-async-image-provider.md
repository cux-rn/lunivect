# RFC-0034 · 异步图片提供器（自定义 URL Scheme、任务系统缩放解码与内存 LRU）

- **状态**：Accepted（2026-12-22，Claude；PR #407）
- **任务**：`T5-OPUS-I`（Opus 参考应用工作包 I）
- **起草**：Neon（2026-12-22）；审定：Claude（2026-12-22）
- **关联文档**：`docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md`、`include/lunivect/image.h`、`include/lunivect/core/job.h`、`include/lunivect/core/fs.h`、`RFC-0021`

---

## 1. 背景与模块边界

音乐库、媒体浏览器、文件树和资源面板需要同时展示大量封面/缩略图。直接调用 `lnv_image_decode` 存在三个问题：
1. 在 UI/owner 线程同步读取磁盘或解码大图会造成掉帧。
2. 全尺寸（如 4096×4096）解码后直接上传显存浪费内存并降低采样质量。
3. 重复滚动或切换页面时缺少统一的在飞请求去重、取消、优先级、失败缓存与字节预算 LRU。

**模块归属与依赖边约束**：
- 放在 `Lunivect::Image` 的独立实验头 `include/lunivect/image_provider.h`（**`OQ-1 = A`**），**不引入任何新运行时依赖**（复用内置 PNG/JPEG 解码器与 Core 的 `LnvJobExecutor` / `LnvJobPool`）。
- **WebP 支持不纳入本 RFC**（需单独 ADR 与许可/体积审查）。
- **零磁盘/网络 IO 在 UI 线程**：核心层不内置 HTTP 客户端、不默认访问文件系统；所有字节拉取经应用显式注册的自定义 URL scheme 回调（在**工作线程**执行）完成。可选便捷回调 `lnv_image_fetch_file` 仅在应用显式注册时链接进入二进制。
- **零额外开销与按需付费**：默认（`desc->jobs == NULL`）**一律惰性创建私有 `LnvJobPool`**，不再借用 `lnv_context_jobs(ctx)`（架构决定 B，2026-12-22）：网络等阻塞拉取会占住共用池，且 `lnv_job_parallel_for` / `lnv_job_group_wait` 会在 owner 线程协助执行共用池任务（违反“界面线程零 IO”）。不创建 `LnvImageProvider` 或无缓存未命中时零线程、零缓存。

---

## 2. 公共 API（`@stability experimental`，`include/lunivect/image_provider.h`）

### 2.1 类型、常量与描述结构

```c
#ifndef LUNIVECT_IMAGE_PROVIDER_H
#define LUNIVECT_IMAGE_PROVIDER_H

#include "lunivect/core/context.h"
#include "lunivect/core/job.h"
#include "lunivect/image.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvImageProvider LnvImageProvider;

typedef uint32_t LnvImageReqId;           /* 0 = invalid */

typedef uint32_t LnvImagePriority;
#define LNV_IMAGE_PRIORITY_LOW    0u      /* 预取 / 屏幕外临近项 */
#define LNV_IMAGE_PRIORITY_NORMAL 1u      /* 默认 */
#define LNV_IMAGE_PRIORITY_HIGH   2u      /* 当前视口可见项 */

typedef uint32_t LnvImageStatus;
#define LNV_IMAGE_STATUS_PENDING   0u     /* 排队或拉取/解码中 */
#define LNV_IMAGE_STATUS_READY     1u     /* 已就绪（像素可在 owner 线程读取） */
#define LNV_IMAGE_STATUS_FAILED    2u     /* 拉取/解码失败或超限 */
#define LNV_IMAGE_STATUS_CANCELLED 3u     /* 已取消或被队列淘汰 */

typedef uint32_t LnvImageRequestFlags;
#define LNV_IMAGE_REQUEST_EXACT_SIZE (1u << 0) /* 跳过尺寸分桶，按精确请求尺寸（受纵横比/上限约束）缩放 */

#define LNV_IMAGE_PROVIDER_MAX_SCHEMES        32u
#define LNV_IMAGE_PROVIDER_MAX_FAILED_ENTRIES 1024u

/**
 * 工作线程回调：按自定义 scheme 读取编码后的图片字节。
 * 实现必须在 `*out_bytes` 中返回使用 `allocator` 分配的缓冲（由框架通过
 * `lnv_free(allocator, *out_bytes, *out_size, 1)` 释放），且长度不得超过 `max_source_bytes`。
 * 必须使用 `lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE)` 检查取消标志；
 * 非零时必须尽快返回 LNV_ERR_CANCELLED，否则 `lnv_image_provider_destroy` 的
 * `lnv_job_group_wait` 会一直等待。会长时间阻塞的来源（如网络）应向
 * `LnvImageProviderDesc::jobs` 传入独立执行器，避免占满共用工作池。
 * 严禁触碰 UI / GPU / owner 线程对象或回调 `provider` 的任何公共函数。
 * @thread worker thread
 */
typedef LnvResult (*LnvImageSchemeFetchFn)(void *user,
                                           const char *uri,
                                           const LnvAtomicU32 *cancel_flag,
                                           size_t max_source_bytes,
                                           const LnvAllocator *allocator,
                                           uint8_t **out_bytes,
                                           size_t *out_size);

/**
 * Optional wake callback invoked once when the ready queue transitions from empty to non-empty,
 * regardless of whether the entry was pushed by a worker thread or the owner thread (cancel,
 * full-queue eviction, or cache hit with `out_immediate == NULL`).
 * Called with NO provider mutex held; never invoked after destroy returns.
 * Because it may fire inside `request` / `cancel`, it must only wake the UI and must NEVER
 * call back into `provider`.
 * @thread worker thread or owner thread
 */
typedef void (*LnvImageReadyNotifyFn)(void *user);

typedef struct LnvImageSchemeDesc {
    uint32_t size;                        /* = sizeof(LnvImageSchemeDesc) */
    const char *scheme;                   /* ASCII [a-z][a-z0-9+.-]{0,31}，首字符必须小写字母，不含 "://" */
    LnvImageSchemeFetchFn fetch;          /* 必填 */
    void *user;                           /* 可空；须在 destroy 完成之前保持有效 */
} LnvImageSchemeDesc;

typedef struct LnvImageProviderDesc {
    uint32_t size;                        /* = sizeof(LnvImageProviderDesc) */
    const LnvJobExecutor *jobs;           /* NULL = 首次未命中时惰性自建私有 LnvJobPool（不借用 ctx 池）；显式传入时须自行承担阻塞与协助执行风险 */
    uint32_t worker_count;                /* 仅惰性自建池时使用；0 = 默认 min(4, max(1, cpu/2))，上限 8 */
    uint32_t concurrency;                 /* 同时在途作业上限；0 = 取 min(默认/worker_count, executor->concurrency) */
    LnvImageReadyNotifyFn on_ready;       /* 可空；就绪队列由空变非空时在锁外触发一次 */
    void *on_ready_user;                  /* 透传给 on_ready；须在 destroy 完成之前保持有效 */
    size_t cache_budget_bytes;            /* 0 = 默认 64 MiB；解码后 RGBA8 字节总预算 */
    size_t max_decode_bytes;              /* 0 = 默认 128 MiB；并发解码按头部估算 RGBA8 峰值上限 */
    size_t max_source_bytes;              /* 0 = 默认 16 MiB；单张编码字节硬上限 */
    uint32_t max_queued_requests;         /* 0 = 默认 512；上限 4096 */
    uint32_t max_target_dim;              /* 0 = 默认 2048；目标缩略图宽高硬上限 */
    LnvImageAlpha output_alpha;           /* 默认 LNV_IMAGE_ALPHA_PREMULTIPLIED */
    LnvImageLimits decode_limits;         /* 传递给 lnv_image_decode（防像素炸弹） */
} LnvImageProviderDesc;

LNV_INLINE LnvImageProviderDesc lnv_image_provider_desc_default(void)
{
    LnvImageProviderDesc d;
    d.size = (uint32_t)sizeof(LnvImageProviderDesc);
    d.jobs = NULL;
    d.worker_count = 0u;
    d.concurrency = 0u;
    d.on_ready = NULL;
    d.on_ready_user = NULL;
    d.cache_budget_bytes = 0u;
    d.max_decode_bytes = 0u;
    d.max_source_bytes = 0u;
    d.max_queued_requests = 0u;
    d.max_target_dim = 0u;
    d.output_alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    d.decode_limits.max_width = 0u;
    d.decode_limits.max_height = 0u;
    d.decode_limits.max_pixels = 0u;
    return d;
}

typedef struct LnvImageRequestDesc {
    uint32_t size;                        /* = sizeof(LnvImageRequestDesc) */
    const char *uri;                      /* 必填，UTF-8，<= 4096 B，必须含 "scheme:" */
    uint32_t target_width;                /* 目标物理像素宽（0 = 按比例推算；均 0 = 原始尺寸；超过 max_target_dim 时按比例缩小） */
    uint32_t target_height;               /* 目标物理像素高（保持纵横比 contain/cover） */
    uint32_t fit_mode;                    /* 0 = contain (<= target), 1 = cover */
    LnvImagePriority priority;            /* LOW / NORMAL / HIGH */
    LnvImageRequestFlags flags;           /* 0 或 LNV_IMAGE_REQUEST_EXACT_SIZE */
} LnvImageRequestDesc;

LNV_INLINE LnvImageRequestDesc lnv_image_request_desc_default(void)
{
    LnvImageRequestDesc r;
    r.size = (uint32_t)sizeof(LnvImageRequestDesc);
    r.uri = NULL;
    r.target_width = 0u;
    r.target_height = 0u;
    r.fit_mode = 0u;
    r.priority = LNV_IMAGE_PRIORITY_NORMAL;
    r.flags = 0u;
    return r;
}

typedef struct LnvImageReadyView {
    uint32_t size;                        /* = sizeof(LnvImageReadyView) */
    LnvImageReqId req_id;
    LnvImageStatus status;
    LnvResult error;                      /* status == FAILED 时的具体错误码 */
    uint32_t width;                       /* 实际输出像素宽（分桶/保比例后可能不同于请求尺寸） */
    uint32_t height;                      /* 实际输出像素高 */
    LnvImageAlpha alpha;
    bool from_cache;                      /* true = 内存 LRU 立即命中（UI 据此决定是否淡入） */
    uint8_t reserved[3];                  /* 必须为 0；消除内部与尾部填充 */
    const uint8_t *rgba_pixels;           /* owner 线程租用视图；在 release(req_id) 或 destroy 前有效 */
    size_t byte_size;
} LnvImageReadyView;
/* 实现头须附静态断言：64 位 sizeof(LnvImageReadyView) == 48u、32 位 == 40u，零内部与尾部填充。 */

typedef struct LnvImageProviderStats {
    uint32_t size;                        /* = sizeof(LnvImageProviderStats) */
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint64_t failed_cache_hits;
    uint64_t inflight_dedups;
    uint64_t completed_count;
    uint64_t failed_count;
    uint64_t cancelled_count;
    uint64_t evicted_count;
    uint64_t total_decode_ns;
    size_t lru_bytes;
    size_t pinned_bytes;
    size_t active_decode_bytes;
    uint32_t active_workers;
    uint32_t queued_requests;
    uint32_t inflight_requests;
    uint32_t failed_cache_entries;
} LnvImageProviderStats;
```

- **不含淡入与占位色（`OQ-3 = B`）**：已移除 `LnvImageFadeMode`、`fade_mode`、`fade_in_ms`、`fade_alpha`、`placeholder_color_rgba` 与 `poll_ready` 的 `now_mono_ns` 参数；淡入属于 UI 动画层职责（UI 已有动画系统并统一处理 `reduced_motion`），`from_cache` 供 UI 判断是否需要淡入。

### 2.2 控制函数与可选文件读取器（完整声明）

```c
/**
 * Create an asynchronous image provider bound to `ctx`.
 * Does NOT spawn worker threads during create (uses `desc->jobs` or `lnv_context_jobs(ctx)`;
 * if that executor is inline, a private `LnvJobPool` is created lazily on the first cache miss).
 * @ownership Borrows `ctx`, `desc`, and `desc->jobs`; caller owns `*out` and destroys it with `lnv_image_provider_destroy`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_create(LnvContext *ctx,
                                            const LnvImageProviderDesc *desc,
                                            LnvImageProvider **out);

/**
 * Mark all queued/in-flight requests cancelled, wait via `lnv_job_group_wait` until every
 * submitted job exits, destroy the private pool (if lazily created), and free all caches.
 * `on_ready` is guaranteed never to be called after this function returns. Accepts NULL.
 * @ownership Consumes `provider`; callers must not hold live `LnvImageReadyView` pointers past return.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_destroy(LnvImageProvider *provider);

/**
 * Register a custom URL scheme (append-only under internal mutex; overwriting is forbidden).
 * @ownership Borrows `provider` and `scheme`; `scheme->user` must stay valid until destroy returns.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED (> 32 schemes),
 *         or LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_register_scheme(LnvImageProvider *provider,
                                                     const LnvImageSchemeDesc *scheme);

/**
 * Request an image at target pixel dimensions. Cache key is
 * `(uri, target_w_bucket, target_h_bucket, fit_mode, output_alpha, exact_flag)`.
 * Always assigns a distinct `*out_id` even when deduplicated with an in-flight request.
 * On LRU hit, writes `*out_immediate` (status = READY, from_cache = true, pinned for `*out_id`)
 * and returns LNV_OK. On failure-cache hit, writes `*out_immediate` (status = FAILED, cached error)
 * and returns LNV_OK (no release required). On miss, if the executor was inline and no private pool
 * exists yet, creates the private `LnvJobPool` lazily (errors from pool creation are returned here).
 * Every non-immediate request produces EXACTLY ONE terminal result (READY / FAILED / CANCELLED)
 * via `lnv_image_provider_poll_ready`, including cancelled requests and LOW-priority requests
 * evicted when the queue is full (reported as CANCELLED).
 * @ownership Borrows `provider` and `req`; writes `*out_id` and optionally `*out_immediate`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (unknown scheme or pool start unsupported),
 *         LNV_ERR_BUSY, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_request(LnvImageProvider *provider,
                                             const LnvImageRequestDesc *req,
                                             LnvImageReqId *out_id,
                                             LnvImageReadyView *out_immediate);

/**
 * Adjust priority of a queued request. Always effective for tasks not yet popped by a worker.
 * No-op for NULL provider, unknown or already-started `id`.
 * @ownership Borrows `provider`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_set_priority(LnvImageProvider *provider,
                                             LnvImageReqId id,
                                             LnvImagePriority priority);

/**
 * Cancel a request on the owner thread. Removes queued requests immediately (emitting CANCELLED
 * to the ready queue) and sets the shared atomic `cancel_flag` if no other active caller shares
 * the in-flight job. No-op for NULL provider or unknown/already-finished `id`.
 * @ownership Borrows `provider`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_cancel(LnvImageProvider *provider, LnvImageReqId id);

/**
 * Pop one completed (READY / FAILED / CANCELLED) result without blocking or running IO/decode.
 * Returned `width` and `height` reflect the actual decoded/scaled dimensions (may differ from requested).
 * Only `LNV_IMAGE_STATUS_READY` holds a pin that requires `lnv_image_provider_release(provider, req_id)`.
 * @ownership Borrows `provider`; writes caller-owned `out_view` (caller sets `out_view->size`).
 * @return true if a view was written, false if no completed result is pending.
 * @thread owner thread
 * @stability experimental
 */
LNV_API bool lnv_image_provider_poll_ready(LnvImageProvider *provider,
                                           LnvImageReadyView *out_view);

/**
 * Release the caller's LRU pin on `id`; once refcount reaches 0 the entry becomes evictable.
 * Harmless no-op for NULL provider, unknown `id`, or FAILED/CANCELLED ids.
 * @ownership Releases pin held for `id`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_release(LnvImageProvider *provider, LnvImageReqId id);

/**
 * Drop all cached sizes and failure-cache records matching `uri`.
 * Already-pinned READY pixels remain valid until their callers invoke `release`.
 * Any in-flight job for `uri` still delivers its terminal result to waiting `req_id`s
 * (pinned if READY), but does NOT insert into the LRU or failure cache.
 * No-op for NULL provider/uri or wrong thread.
 * @ownership Borrows `provider` and `uri`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_invalidate(LnvImageProvider *provider, const char *uri);

/**
 * Immediately free all unpinned LRU cache entries AND clear the failure cache
 * (e.g. on LNV_EVENT_LOW_MEMORY).
 * @ownership Borrows `provider`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_clear_cache(LnvImageProvider *provider);

/**
 * Snapshot cache/queue/decode statistics.
 * @ownership Borrows `provider`; writes caller-owned `out` (caller sets `out->size`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or `out->size` too small), or LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_get_stats(const LnvImageProvider *provider,
                                               LnvImageProviderStats *out);

/**
 * Optional built-in `LnvImageSchemeFetchFn` backed by `lnv_fs_read_all`.
 * `user` must be a non-NULL borrowed `const LnvFileSystem *` (e.g. created with
 * `lnv_dir_file_system_create`, keeping `file://` URIs confined to its root directory).
 * Strips the `"file://"` prefix, enforces `max_source_bytes` before reading/allocating,
 * and checks `cancel_flag` before invoking `lnv_fs_read_all`.
 * Explicitly registered by the app; omitted from static links when unused.
 * @ownership Borrows `user`, `uri`, `cancel_flag`, and `allocator`; caller frees `*out_bytes` via `lnv_free`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_CANCELLED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_NOT_FOUND,
 *         LNV_ERR_ACCESS_DENIED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
 * @thread worker thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_fetch_file(void *user,
                                       const char *uri,
                                       const LnvAtomicU32 *cancel_flag,
                                       size_t max_source_bytes,
                                       const LnvAllocator *allocator,
                                       uint8_t **out_bytes,
                                       size_t *out_size);

/** The same for any file of this computer; `user` is not used. 2027-01-02, see below. */
LNV_API LnvResult lnv_image_fetch_local_file(void *user, const char *uri, const LnvAtomicU32 *cancel_flag, size_t max_source_bytes,
                                             const LnvAllocator *allocator, uint8_t **out_bytes, size_t *out_size);

LNV_EXTERN_C_END

#endif /* LUNIVECT_IMAGE_PROVIDER_H */
```

---

## 3. 调度、就绪通知、内存预算与安全边界

1. **复用 Core 任务系统（不自建线程池）**：
   - `provider` 自己维护按优先级分桶的待办队列，**同优先级采用后进先出（LIFO）**，保证快速滚动时最新请求的可见项最先解码。
   - 提交给 `LnvJobExecutor` 的作业是通用的“从待办队列弹出一个当前最该做任务并执行”的拉取作业，**同时在途作业数不超过 `concurrency`**。这样在工作线程弹出前，`set_priority` 与 `cancel` 对所有排队任务始终有效。
   - `desc->jobs == NULL` 时**不借用 `lnv_context_jobs(ctx)`**，而是在第一次缓存未命中时调用 `lnv_job_pool_create` 惰性创建私有线程池（线程数 `worker_count`，默认 `min(4, max(1, cpu/2))`），创建失败直接由那次 `request` 返回。应用显式传入 `desc->jobs` 时照用，但须自行承担阻塞共用池与 owner 线程协助执行 `fetch` 的风险。
   - `destroy` 置位全局停止与所有原子 `cancel_flag`，调用 `lnv_job_group_wait` 等待全部在途作业结束，再销毁私有池（若有）与缓存。
2. **就绪唤醒通知（无锁、无例外规则，架构决定 A）**：
   - 就绪队列在上次被 `poll_ready` 取空之后第一次有新条目时，**先释放内部互斥锁**，再调用一次 `desc->on_ready(desc->on_ready_user)`，不管条目来自工作线程还是 owner 线程（取消、满队列淘汰、`out_immediate == NULL` 的缓存命中均算）。
   - 因可能在 `request` / `cancel` 内部同步触发，回调只能唤醒界面，不得再调用提供器的函数。
   - `destroy` 在 `lnv_job_group_wait` 完成后返回，保证返回后绝不再调用 `on_ready`。
3. **解码峰值内存预算（`max_decode_bytes`）与缩放质量（架构决定 C）**：
   - 解码前先调 `lnv_image_info` 读取头部宽高并按溢出检查估算 RGBA8 字节数；校验 `decode_limits`（防像素炸弹）。
   - 并发解码估算总字节数不得超过 `max_decode_bytes`（默认 `128 MiB`）；若单张估算超过 `max_decode_bytes`，等待 `active_decode_bytes == 0` 后单独解码。
   - 解码后立即在工作线程缩放：**缩小改用逐轴独立的面积平均**（每个目标像素取覆盖源区间并按边缘覆盖比例加权），**放大仍用双线性**；逐行流式处理，临时内存仅需 `O(目标宽度)`。**缩放全程先预乘 Alpha 再滤波，最后按 `output_alpha` 转换输出**；**滤波在 sRGB 编码值上进行**。原始大图缓冲立即释放，不进入 LRU。
4. **成功 LRU、失败缓存与失效**：
   - 成功条目按 `refcount`（pin）+ 双向链表维护 LRU 顺序；仅 `refcount == 0` 条目可驱逐；全部 pinned 且超预算时临时超支，在 `release` 时立即回收。
   - 失败结果仅白名单内的可重复错误（`NOT_FOUND`、`INVALID_DATA`、`UNSUPPORTED`、`LIMIT_EXCEEDED`）写入独立有界失败缓存（上限 `1024` 条）；`ACCESS_DENIED`（Windows 下含临时共享冲突 `ERROR_SHARING_VIOLATION`）、`CANCELLED`、`OUT_OF_MEMORY`、`IO` 及建池失败均不写入；`clear_cache` 或 `invalidate(provider, uri)` 时清除。
   - `invalidate(provider, uri)` 移除该 `uri` 的全部尺寸与失败记录，已租出像素保持有效至 `release`，在途作业完成后仍向对应 `req_id` 送达一次终态结果（`READY` 照常 pin 给调用方），但不写回 LRU 或失败缓存。
5. **精确结果计数**：
   - 每次 `request` 返回唯一 `LnvImageReqId`（去重时亦然）。
   - 除立即命中（`out_immediate` 返回 `READY` 或缓存 `FAILED`）外，每个 `req_id` 在 `poll_ready` 中**恰好产生一个终态结果**（`READY` / `FAILED` / `CANCELLED`），包括被取消及队列满时被淘汰的 `LOW` 请求（报 `CANCELLED`）。
   - 仅 `READY` 需要 `release`，对其他 `id` 调用 `release` 为无害空操作。
6. **不可信输入边界**：
   - `uri` ≤ 4096 B（一个中文长文件名编码以后有 2300 B）、合法 UTF-8、禁止控制字符；`scheme` ≤ 32 B。
   - `fetch` 返回字节数 > `max_source_bytes` 时立即释放并返回 `LNV_ERR_LIMIT_EXCEEDED`。
   - 所有字节计算经 `lnv_mul_overflow_size` / `lnv_add_overflow_size` 保护。
   - （2026-12-25 补，`KI-2051`）`lnv_image_fetch_file` 去掉 `file://` 和一个 `/` 之后解码 `%XX`；地址相对资源根，不是本地路径。
   - （2027-01-02 补）`lnv_image_fetch_local_file` 读这台电脑上的任何文件，地址就是 `lnv_url_from_file_path` 给的那种；给让用户自己选文件夹的程序用。
     它是另一个函数，不是“`user` 给 `NULL` 就是整台电脑”：忘了填就等于把所有文件开放给地址。别的电脑（Windows 的网络共享）、设备、管道都拒绝。单独一个源文件，不用就不进程序。
   - `lnv_image_fetch_file` 要求传入沙箱化 `const LnvFileSystem *` 并在读取前传递 `max_source_bytes` 给 `lnv_fs_read_all`。

### 3.1 跨平台实现与能力边界

| 平台 | 执行器 / 解码 / 缩放 | 特点与做不到的地方 |
| :--- | :--- | :--- |
| Windows / Linux / macOS | Core `LnvJobExecutor`（惰性回退 `LnvJobPool`）；内置 Wuffs PNG/JPEG；纯 C17 预乘 box + bilinear（sRGB 值） | 无平台专有代码；不包含 HTTP 客户端、磁盘扫描、ICC 色彩管理、WebP / GIF / HEIC / AVIF 解码或 GPU 纹理压缩 |
| Android / iOS | 同上（纯 C17 可移植实现），低内存时由应用转发 `LNV_EVENT_LOW_MEMORY` 调用 `clear_cache` | 不调用 `BitmapFactory` / `ImageIO` 硬解；默认并发受限于 `min(4, max(1, cpu/2))`（上限 8） |
| 无法启动线程的环境 | 若 `desc->jobs` 为 inline 且惰性 `lnv_job_pool_create` 失败，`request` 返回错误码 | 不在 owner 线程同步回退解码，以免破坏“零 UI 阻塞”契约；宿主可传入自定义执行器 |

---

## 4. 尺寸分桶与缓存键（已定案）

- 默认**向上取整**分桶（上限钳至 `max_target_dim`）：
  - `dim <= 64` → 向上取 `8` 的倍数（防止小图标被过度放大/缩小产生锯齿）；
  - `64 < dim <= 256` → 向上取 `32` 的倍数；
  - `dim > 256` → 向上取 `64` 的倍数。
- 当 `req->flags & LNV_IMAGE_REQUEST_EXACT_SIZE` 置位时跳过分桶，用于像素级清晰度场景。
- 缓存键为 `(uri, target_w_bucket, target_h_bucket, fit_mode, output_alpha, exact_flag)`；返回给调用方的 `width`/`height` 可能与请求值不同。

---

## 5. 与 UI / `LnvRender2D` 的集成边界

- `Lunivect::Image` **不依赖** `Render2D` 或 `UI`。
- 淡入动画与占位颜色统一由 UI 层负责（复用现有动画系统与 `reduced_motion`，参考 `from_cache` 决定是否播淡入）。
- 后续独立 PR 可在 `UI` 层提供可选适配器：主线程 `poll_ready` 拿到像素后由 `LnvRender2D` 上传纹理，销毁/换图时调用 `release` / `cancel`。

---

## 6. 验证计划

- Host 单测（ASan / TSan / UBSan）：
  - 自定义 scheme 注册校验、未知 scheme `UNSUPPORTED`、重复 scheme `ALREADY_EXISTS`；`lnv_image_fetch_file` 越界/超限/`..` 逃逸拒绝。
  - `on_ready` 仅在队列空→非空时触发一次、无锁调用（回调内可安全调用或记录不死锁）、`destroy` 后零触发。
  - 复用外部 `LnvJobExecutor` 不创建线程；inline 执行器下首次未命中才惰性创建私有池；`destroy` 经 `lnv_job_group_wait` 干净退出。
  - 并发去重下不同 `req_id` 恰好各获一个终态结果；同优先级 LIFO 顺序；`HIGH` 抢占 `LOW`；满队列淘汰 `LOW` 上报 `CANCELLED`。
  - owner 线程取消排队与在途任务（原子 `cancel_flag` 无 data race）；`max_decode_bytes` 并发峰值限流与超限单张独占解码。
  - 缩放预乘 Alpha 边缘无杂色、尺寸分桶（8/32/64）与 `LNV_IMAGE_REQUEST_EXACT_SIZE`。
  - 失败缓存（1024 上限）命中不重拉；`invalidate(uri)` 清理全尺寸与失败缓存、已 pin 视图保持有效、在途结果不回填缓存；`clear_cache` 同时清理 unpinned LRU 与失败缓存。
  - 静态断言检查 `LnvImageReadyView` 零内部/尾部填充（64 位 48 B、32 位 40 B）。
  - 零开销：不创建 `LnvImageProvider` 时无线程创建；不注册 `lnv_image_fetch_file` 时链接 map 无该符号。

---

## 7. 开放问题结论（已定案，Claude，2026-12-22）

- **`OQ-1 = A`**：新增独立实验头 `include/lunivect/image_provider.h`（不改动极简 `image.h`）。
- **`OQ-2 = B`（2026-12-22 PR #410 修订）**：`desc->jobs == NULL` 时**一律**在首次缓存未命中时惰性创建私有 `LnvJobPool`（`worker_count` 默认 `min(4, max(1, cpu/2))`），不再借用 `lnv_context_jobs(ctx)`，防止阻塞拉取占住共用池或经协助执行落回 owner 线程。
- **`OQ-3 = B`**：删除提供器内淡入与占位色（`LnvImageFadeMode`、`fade_in_ms`、`fade_alpha`、`placeholder_color_rgba`、`now_mono_ns`），仅保留 `from_cache`，淡入交由 UI 动画系统统一处理。
- **PR #410 架构决定 A / B / C（2026-12-22，Claude）**：(A) 就绪队列由空变非空一律锁外触发一次 `on_ready`（含 owner 线程入队，回调不得重入提供器）；(B) 见上方 `OQ-2` 修订；(C) 缩小改为逐轴面积平均、放大仍为双线性，逐行处理临时内存 `O(目标宽度)`。
