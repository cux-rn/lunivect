# RFC-0034 · 异步图片提供器（自定义 URL Scheme、线程池缩放解码与内存 LRU）

- **状态**：Draft（待架构审定；`OQ-1`–`OQ-3` 见 §7）
- **任务**：`T5-OPUS-I`（Opus 参考应用工作包 I）
- **起草**：Neon（2026-12-22）
- **关联文档**：`docs/architecture/07-memory-and-lifetime.md`、`08-threading.md`、`docs/api/01-c-api-conventions.md`、`include/lunivect/image.h`、`RFC-0021`

---

## 1. 背景与模块边界

音乐库、媒体浏览器、文件树和资源面板经常需要同时展示成百上千张封面/缩略图。直接调用 `lnv_image_decode` 存在三个问题：
1. 在 UI/owner 线程同步读取磁盘或解码大图会造成明显掉帧（违反响应预算）。
2. 全尺寸（如 4096×4096）解码后直接上传显存，既浪费内存又降低采样质量。
3. 重复滚动或反复切换页面时没有统一的在飞请求去重、取消、优先级与字节预算 LRU。

**模块归属与依赖边约束**：
- 放在 `Lunivect::Image`（`include/lunivect/image_provider.h` 独立实验头，或并入 `image.h` —— 见 `OQ-1`），**不引入任何新运行时依赖**（继续复用内置 PNG/JPEG 解码器与 `LnvThread`/`LnvMutex`/`LnvCondVar`）。
- **WebP 支持不纳入本 RFC**（需单独 ADR 与许可/体积审查）。
- **零磁盘/网络 IO 在 UI 线程**：核心层不内置 HTTP 客户端、不直接访问文件系统；所有字节拉取全部通过应用注册的自定义 URL scheme 回调（在**工作线程**执行）完成。
- **零额外开销保证**：应用不创建 `LnvImageProvider` 时，不启动工作线程、不分配缓存、静态链接下可被死代码消除（按需付费）。

---

## 2. 公共 API 草案（`@stability experimental`）

### 2.1 类型、常量与描述结构

```c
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
#define LNV_IMAGE_STATUS_CANCELLED 3u     /* 已取消 */

typedef uint32_t LnvImageFadeMode;
#define LNV_IMAGE_FADE_DEFAULT 0u         /* 使用提供器默认 fade_in_ms */
#define LNV_IMAGE_FADE_NONE    1u         /* 缓存命中或显式跳过淡入 */

/**
 * 工作线程回调：按自定义 scheme 读取编码后的图片字节。
 * 实现必须在 `*out_bytes` 中返回使用 `allocator` 分配的缓冲（由框架通过
 * `lnv_free(allocator, *out_bytes, *out_size, 1)` 释放），并在返回前检查 `cancel_flag`
 * （非零时尽快返回 LNV_ERR_CANCELLED）。
 * 严禁触碰 UI / GPU / owner 线程对象或回调 `provider` 的非 `cancel` 函数。
 * @thread worker thread
 */
typedef LnvResult (*LnvImageSchemeFetchFn)(void *user,
                                           const char *uri,
                                           const uint32_t *cancel_flag,
                                           const LnvAllocator *allocator,
                                           uint8_t **out_bytes,
                                           size_t *out_size);

#define LNV_IMAGE_PROVIDER_MAX_SCHEMES 32u

typedef struct LnvImageSchemeDesc {
    uint32_t size;                        /* = sizeof(LnvImageSchemeDesc) */
    const char *scheme;                   /* ASCII 小写字母/数字/+/-/.，<= 32 B，不含 "://"，如 "cover" */
    LnvImageSchemeFetchFn fetch;          /* 必填 */
    void *user;                           /* 可空；须在 destroy 完成之前保持有效 */
} LnvImageSchemeDesc;

typedef struct LnvImageProviderDesc {
    uint32_t size;                        /* = sizeof(LnvImageProviderDesc) */
    uint32_t worker_count;                /* 0 = 默认 min(4, max(1, cpu/2))；上限 8 */
    size_t cache_budget_bytes;            /* 0 = 默认 64 MiB；解码后 RGBA8 字节总预算 */
    size_t max_source_bytes;              /* 0 = 默认 16 MiB；单张编码字节硬上限 */
    uint32_t max_queued_requests;         /* 0 = 默认 512；上限 4096 */
    uint32_t max_target_dim;              /* 0 = 默认 2048；目标缩略图宽高硬上限 */
    uint32_t fade_in_ms;                  /* 默认 150；命中内存 LRU 时建议不淡入 */
    LnvImageAlpha output_alpha;           /* 默认 LNV_IMAGE_ALPHA_PREMULTIPLIED */
    LnvImageLimits decode_limits;         /* 传递给 lnv_image_decode（防像素炸弹） */
} LnvImageProviderDesc;

LNV_INLINE LnvImageProviderDesc lnv_image_provider_desc_default(void)
{
    LnvImageProviderDesc d;
    d.size = (uint32_t)sizeof(LnvImageProviderDesc);
    d.worker_count = 0u;
    d.cache_budget_bytes = 0u;
    d.max_source_bytes = 0u;
    d.max_queued_requests = 0u;
    d.max_target_dim = 0u;
    d.fade_in_ms = 150u;
    d.output_alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    d.decode_limits.max_width = 0u;
    d.decode_limits.max_height = 0u;
    d.decode_limits.max_pixels = 0u;
    return d;
}

typedef struct LnvImageRequestDesc {
    uint32_t size;                        /* = sizeof(LnvImageRequestDesc) */
    const char *uri;                      /* 必填，UTF-8，<= 1024 B，必须含 "scheme:" */
    uint32_t target_width;                /* 目标物理像素宽（0 = 按比例推算；均 0 = 原始尺寸受限于 decode_limits） */
    uint32_t target_height;               /* 目标物理像素高（保持纵横比 cover/contain） */
    uint32_t fit_mode;                    /* 0 = contain (<= target), 1 = cover */
    LnvImagePriority priority;            /* LOW / NORMAL / HIGH */
    LnvImageFadeMode fade_mode;           /* DEFAULT / NONE */
    uint32_t placeholder_color_rgba;      /* 占位纯色（无占位纹理时用于淡入前显示） */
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
    r.fade_mode = LNV_IMAGE_FADE_DEFAULT;
    r.placeholder_color_rgba = 0u;
    return r;
}

typedef struct LnvImageReadyView {
    uint32_t size;                        /* = sizeof(LnvImageReadyView) */
    LnvImageReqId req_id;
    LnvImageStatus status;
    LnvResult error;                      /* status == FAILED 时的具体错误码 */
    uint32_t width;
    uint32_t height;
    LnvImageAlpha alpha;
    const uint8_t *rgba_pixels;           /* owner 线程租用视图；在 release(req_id) 或 destroy 前有效 */
    size_t byte_size;
    bool from_cache;                      /* true = 内存 LRU 立即命中（UI 可跳过淡入） */
    float fade_alpha;                     /* [0, 1]，依据 fade_in_ms 与就绪时间计算的建议不透明度 */
} LnvImageReadyView;

typedef struct LnvImageProviderStats {
    uint32_t size;                        /* = sizeof(LnvImageProviderStats) */
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint64_t inflight_dedups;
    uint64_t completed_count;
    uint64_t failed_count;
    uint64_t cancelled_count;
    uint64_t evicted_count;
    uint64_t total_decode_ns;
    size_t lru_bytes;
    size_t pinned_bytes;
    uint32_t active_workers;
    uint32_t queued_requests;
    uint32_t inflight_requests;
} LnvImageProviderStats;
```

### 2.2 控制函数（完整声明）

```c
/**
 * Create an asynchronous image provider bound to `ctx`.
 * Workers start on creation when `worker_count` > 0 (or default); see OQ-2.
 * @ownership Borrows `ctx` and `desc`; caller owns `*out` and destroys it with `lnv_image_provider_destroy`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO (thread start failed).
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_create(LnvContext *ctx,
                                            const LnvImageProviderDesc *desc,
                                            LnvImageProvider **out);

/**
 * Cancel all queued/in-flight requests, join every worker thread, and release all cached pixels.
 * Accepts NULL.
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
 * `(uri, target_w_bucket, target_h_bucket, fit_mode, output_alpha)`.
 * On LRU hit, fills `*out_immediate` (status = READY, from_cache = true, fade_alpha = 1.0f) and
 * returns LNV_OK with a pinned `*out_id` that must be released with `lnv_image_provider_release`.
 * On miss, deduplicates identical in-flight keys (promoting priority to `max(old, new)`) or
 * enqueues a worker job; when full, evicts oldest LOW queued job first, else returns LNV_ERR_BUSY.
 * @ownership Borrows `provider` and `req`; writes `*out_id` (and optionally `*out_immediate`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (unknown scheme), LNV_ERR_BUSY,
 *         LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @thread owner thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_provider_request(LnvImageProvider *provider,
                                             const LnvImageRequestDesc *req,
                                             LnvImageReqId *out_id,
                                             LnvImageReadyView *out_immediate);

/**
 * Adjust priority of a queued request. No-op for NULL provider, unknown/completed `id`.
 * @ownership Borrows `provider`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_set_priority(LnvImageProvider *provider,
                                             LnvImageReqId id,
                                             LnvImagePriority priority);

/**
 * Cancel a request. Sets the atomic `cancel_flag` if no other caller shares the in-flight job.
 * No-op for NULL provider or unknown/already-finished `id`.
 * @ownership Borrows `provider`.
 * @return None.
 * @thread any-thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_cancel(LnvImageProvider *provider, LnvImageReqId id);

/**
 * Pop one completed (READY/FAILED/CANCELLED) result without blocking or running IO/decode.
 * If `out_view->status == LNV_IMAGE_STATUS_READY`, its entry is pinned for `out_view->req_id`
 * and `out_view->rgba_pixels` stays valid until `lnv_image_provider_release(provider, req_id)`
 * or `lnv_image_provider_destroy`. Also computes `fade_alpha` from `now_mono_ns`.
 * @ownership Borrows `provider`; writes caller-owned `out_view` (caller sets `out_view->size`).
 * @return true if a view was written, false if no completed result is pending.
 * @thread owner thread
 * @stability experimental
 */
LNV_API bool lnv_image_provider_poll_ready(LnvImageProvider *provider,
                                           int64_t now_mono_ns,
                                           LnvImageReadyView *out_view);

/**
 * Release the caller's LRU pin on `id`; once refcount reaches 0 the entry becomes evictable.
 * No-op for NULL provider or unknown `id`.
 * @ownership Releases pin held for `id`.
 * @return None.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_image_provider_release(LnvImageProvider *provider, LnvImageReqId id);

/**
 * Immediately free all unpinned LRU cache entries (e.g. on LNV_EVENT_LOW_MEMORY).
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
```

---

## 3. 线程模型、缩放解码与安全边界

1. **零 UI 线程阻塞**：`request` 仅做参数校验、LRU 哈希查找与任务入队；磁盘/数据库/内存封面的读取与 `lnv_image_decode` + 缩放全部在工作线程执行。
2. **按目标像素缩放**：
   - 解码后立即在工作线程用双线性 / box prefilter（大倍率缩小先整数 2× box 降采样防混叠，再双线性至目标尺寸）缩放到 `target_width x target_height`，**原始大图像素立刻释放，绝不进入 LRU 或 GPU 上传**。
   - 若解码前已知源文件尺寸且为 JPEG/PNG 头部：先调 `lnv_image_info` 校验 `decode_limits`，超限直接失败并返回 `LNV_ERR_LIMIT_EXCEEDED`。
3. **内存 LRU 与 pinning**：
   - 缓存条目按 `refcount`（pin）+ 双向链表维护 LRU 顺序。
   - 仅当 `refcount == 0` 的条目可被驱逐；若全部条目均 pinned 且总字节超过 `cache_budget_bytes`，允许新就绪条目临时超出预算并在释放 pin 时立即回收（避免正在绘制的像素被释放后使用）。
   - 所有字节计算经 `lnv_mul_overflow_size` / `lnv_add_overflow_size` 保护。
4. **占位与淡入**：
   - `PENDING` 阶段由调用方绘制 `placeholder_color_rgba`（或可选占位图像）。
   - 非缓存命中首次 `READY` 时记录 `ready_mono_ns`（`lnv_time_now_ns()`）；`fade_alpha = clamp((now - ready_mono_ns) / fade_in_ms, 0, 1)`，命中 LRU 时 `from_cache = true` 且 `fade_alpha = 1.0f`（不闪烁）。
   - 尊重系统 `reduced_motion`：当 UI/App 启用 `reduced_motion` 时直接跳至 `fade_alpha = 1.0f`。
5. **不可信输入边界**：
   - `uri` ≤ 1024 B、合法 UTF-8、禁止控制字符；`scheme` ≤ 32 B。
   - `fetch` 返回的字节数 > `max_source_bytes` 时立即释放并返回 `LNV_ERR_LIMIT_EXCEEDED`（不送入解码器）。
   - `lnv_image_decode` 强制传入 `decode_limits`（防压缩炸弹）。
   - 若工作线程回调发生重入/调用 `provider` 公共函数（非 `cancel`），文档严禁（调试期记录线程 ID 并断言/返回 `LNV_ERR_WRONG_THREAD`）。

### 3.1 跨平台实现与能力边界

| 平台 | 线程 / 解码 / 缩放 | 特点与做不到的地方 |
| :--- | :--- | :--- |
| Windows / Linux / macOS | `LnvThread` + `LnvMutex` + `LnvCondVar`；内置 Wuffs PNG/JPEG；纯 C17 box + bilinear 缩放 | 无平台专有代码；不包含 HTTP 客户端、磁盘扫描、ICC 色彩管理、WebP / GIF / HEIC / AVIF 解码或 GPU 纹理压缩 |
| Android / iOS | 同上（纯 C17 可移植实现），低内存时由应用转发 `LNV_EVENT_LOW_MEMORY` 调用 `clear_cache` | 不调用 `BitmapFactory` / `ImageIO` 硬解；默认线程数应按移动端核数受限在 `min(4, max(1, cpu/2))`（上限 8） |
| 无线程创建能力环境 | `lnv_image_provider_create` 返回 `LNV_ERR_IO` | 不做隐藏的 owner 线程同步回退解码，以免破坏“零 UI 阻塞”契约 |

---

## 4. 尺寸分桶与缓存键

- 为防止拖拽缩放时每 1 px 都触发重新解码，`target_width` / `target_height` 按 16 px 或 2 的幂次分桶？建议**默认向上取整到 64 px 倍数（≤ 256 px 时 32 px 倍数）**，上限钳至 `max_target_dim`。
- 同一 `uri` 请求更大尺寸且未命中时触发新解码；若已有更大尺寸缓存条目，是否允许直接返回降采样视图作为暂态占位由 UI 层决定（避免实现复杂度膨胀）。

---

## 5. 与 UI / `LnvRender2D` 的集成边界（非强制依赖）

- `Lunivect::Image` **不依赖** `Render2D` 或 `UI`。
- 后续独立小 PR 可在 `UI` 层（`Image` 控件）提供可选绑定回调或桥接适配器：主线程 `poll_ready` 拿到 `rgba_pixels` 后由 `LnvRender2D` 创建/复用 GPU 纹理，并在控件销毁/换图时调 `release` / `cancel`。
- 未启用 `LnvImageProvider` 的应用对 `UI` 与 `Image` 体积零影响。

---

## 6. 验证计划

- Host 单测（ASan / TSan / UBSan）：
  - 自定义 scheme 注册校验、未知 scheme 返回 `UNSUPPORTED`、重复 scheme 返回 `ALREADY_EXISTS`。
  - 并发 64 请求在飞去重与优先级抢占（`HIGH` 先于 `LOW` 完成）。
  - 取消已排队与正在 `fetch` 中的任务（验证 `cancel_flag` 置位且无泄漏、无回调后使用）。
  - 目标像素缩放（例如 1024×1024 PNG 缩至 64×64）验证输出尺寸与 LRU 仅计入缩放后字节。
  - LRU 预算驱逐与 `pin` 保护（pinned 条目不被驱逐，unpin 后立即回落至预算内）。
  - `fetch` 返回超 `max_source_bytes` 与像素炸弹被拒绝；`uri` 溢出/非法 UTF-8 被拒绝。
  - `LNV_EVENT_LOW_MEMORY` 调用 `clear_cache` 正确回收 unpinned 字节。
  - 零线程/零开销：仅链接 `Lunivect::Image` 且不调用 `lnv_image_provider_create` 时无额外线程创建（链接 map 验证）。
- 基准：500 张 512×512 PNG 并发冷启动解码耗时、峰值 RSS、LRU 命中延迟与 UI 线程单帧阻塞时间（目标 < 0.2 ms）。

---

## 7. 开放问题（最多 3 个，待 Claude 审定）

- **`OQ-1`（头文件位置）**：
  - **A（推荐）**：新增独立实验头 `include/lunivect/image_provider.h`（与 `media_controls.h` 一致，不污染现有极简 `image.h`）。
  - **B**：直接追加到 `include/lunivect/image.h`。
- **`OQ-2`（工作线程启动时机）**：
  - **A（推荐）**：`lnv_image_provider_create` 时按 `worker_count` 启动（行为确定、出错立即回报）。
  - **B**：首次 `request` 未命中缓存时惰性启动。
- **`OQ-3`（`LNV_IMAGE_FADE_DEFAULT` 时淡入时钟归属）**：
  - **A（推荐）**：由 `provider` 依据 `now_mono_ns` 计算 `fade_alpha` 字段随视图返回（调用方只需传 `now_mono_ns` 即可复用统一淡入曲线，并自动在 `from_cache = true` 时为 `1.0f`）。
  - **B**：`provider` 只返回 `from_cache` 与 `ready_mono_ns`，淡入插值全交由 UI 动画层计算。
