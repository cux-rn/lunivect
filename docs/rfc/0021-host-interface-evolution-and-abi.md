# RFC-0021: 宿主接口表演进机制（`TD-004`）与 1.0 C ABI 兼容规则

- 状态：**Accepted（2026-12-13，Claude）**
- 作者：Neon
- 审查者：Claude
- 关联任务 / ADR / RFC：`T4S-RFC-01`、`T4S-API-01`、`T4S-ABI-01`、`TD-004`；前置规范 `specs/1.0-stable-scope.md`（Accepted，PR #177）、`docs/tasks/phase4s-taskbook.md`（§4）、`docs/api/01-c-api-conventions.md`（§2.1、§3）、`docs/architecture/12-build-test-release.md`（§5）、`docs/architecture/07-memory-and-lifetime.md`（§1）

---

## 1. 动机

`specs/1.0-stable-scope.md`（Accepted，PR #177）已确定 Lunivect 1.0 的稳定边界（41 份公共文件、**699 个 `@stability stable` 导出符号**）。在 1.0 ABI 冻结之前，必须先解决登记于 `TECH_DEBT.md` 的结构性债务 **`TD-004`**：

1. Core 模块的 4 个核心宿主接口表（`LnvAllocator`、`LnvFileSystem`、`LnvJobExecutor`、`LnvLogSink`）与 Platform 模块的嵌入式宿主服务表（`LnvPlatformHostServices`）目前**缺少 `uint32_t size` 首字段或版本协商机制**。事实上，`LnvFileSystem` 在 Phase 1–4 中已经两次在末尾追加可选回调（`map`/`unmap` 与 `seek`），这仅在 0.x 阶段安全；一旦进入 1.0，若继续追加成员，新版本库读取旧版本宿主传入的结构体会发生**越界读与崩溃**。此外，Text 模块的 `LnvGlyphRasterDesc` 在 Phase 2 已扩展过一次（`foreground`/`palette`），未来仍需支持可变字体轴或子像素定位等扩展，亦需在 1.0 前补齐 `uint32_t size`。
2. 仓库中其余 8 个较晚设计的接口表（`LnvUiHostServices`、`LnvModelVtbl`、`LnvListModelVtbl`、`LnvListViewDelegate`、`LnvWidgetCallbacks`、`LnvLayoutResolveHooks`、`LnvMediaReader`、`LnvGpuBackendInterface`）均已采用首字段 `uint32_t size` + `LNV_DESC_HAS` 方案，但全仓尚无统一的 1.0 ABI 兼容规则文档约束结构体分类（带 `size` 可扩展结构、按值嵌入/数组元素固定布局结构、只写输出结构）、枚举演进与废弃标记（`LNV_DEPRECATED`），导致下游 `T4S-API-01` 与 `T4S-ABI-01` 缺少成文依据。

本 RFC 不新增运行时依赖、不新增模块依赖边，在 1.0 冻结前一次性完成宿主接口表演进机制与 1.0 ABI 规则的定型。

---

## 2. 全仓宿主接口表与回调结构盘点

经实盘扫描全部 41 份 `include/lunivect/` 公共头文件，仓库内全部包含函数指针的公共结构体共 **21 个**，按 1.0 稳定归属与现有 `size` 状态分为五组：

### 2.1 A 组：1.0 `stable` 已有 `uint32_t size` 的宿主接口表（6 个，保持机制并统一校验）

| 结构体 | 头文件 | 传递方式 | 1.0 处置 |
|---|---|---|---|
| `LnvUiHostServices` | `ui.h` | `const LnvUiHostServices *`（嵌入拷贝） | 保持首字段 `uint32_t size`，核对所有可选字段均用 `LNV_DESC_HAS` 守卫 |
| `LnvModelVtbl` | `ui.h` | `LnvModel { const LnvModelVtbl *vtbl; void *self; }` | 同上 |
| `LnvListModelVtbl` | `ui.h` | `LnvListModel { const LnvListModelVtbl *vtbl; void *self; }` | 同上（含可选 `index_of_key`） |
| `LnvListViewDelegate` | `ui.h` | `const LnvListViewDelegate *`（拷贝） | 同上 |
| `LnvWidgetCallbacks` | `ui.h` | `const LnvWidgetCallbacks *`（拷贝） | 同上（已含 14 个回调，文档推荐 C99 指定初始化器，对应 `#152`） |
| `LnvLayoutResolveHooks` | `layout.h` | `const LnvLayoutResolveHooks *`（借用） | 同上 |

### 2.2 B 组：1.0 `stable` 缺失 `uint32_t size` 且按指针传递的宿主接口表（5 个，**本 RFC 解决目标**）

| 结构体 | 头文件 | 当前首字段 | 传递与持有方式 | 历史/未来演进需求 |
|---|---|---|---|---|
| `LnvAllocator` | `core/alloc.h` | `alloc` | `const LnvAllocator *`（`LnvContextDesc` 借用，大量 Core 容器/API 直接接收） | 2026-12-21 定案（A1）：1.x **冻结为第 ③ 类**（无尾部扩展需求，`LnvTrackingAllocator` 保持按值内嵌） |
| `LnvFileSystem` | `core/fs.h` | `open_read` | `const LnvFileSystem *`（`LnvContextDesc`、`lnv_fs_*`、`lnv_pak_open_fs` 借用） | 已两次追加 `map`/`unmap` 与 `seek`，1.x 可能追加 `stat`/目录遍历等可选回调 |
| `LnvJobExecutor` | `core/job.h` | `submit` | `const LnvJobExecutor *`（`LnvContextDesc`、`lnv_job_*` 借用） | 未来可能追加带优先级/亲和性提交或取消可选回调 |
| `LnvLogSink` | `core/log.h` | `write` | `const LnvLogSink *`（`LnvContextDesc`、`lnv_log_*` 借用） | 未来可能追加 `flush` 或结构化扩展回调 |
| `LnvPlatformHostServices` | `platform.h` | `user` | `const LnvPlatformHostServices *`（`LnvPlatformDesc::host`，创建时按值拷贝） | 与 `LnvUiHostServices` 对偶，1.x 可能追加 `open_url` / 文件对话框 / 拖放等宿主桥接回调 |

### 2.3 C 组：按值嵌入或数组提交的固定布局回调结构（2 个，不加 `size`）

| 结构体 | 头文件 | 原因与 1.0 ABI 约束 |
|---|---|---|
| `LnvAppCallbacks` | `app.h` | **按值嵌入在 `LnvAppDesc` 中部**（位于 `frame_stats_capacity`、`theme`、`theme_options` 之前）。即使给它加 `size`，1.x 也不可能向其追加字段（否则会偏移外层 `LnvAppDesc` 后续字段导致 ABI 破坏）。因此 `LnvAppCallbacks` 在 1.0 定为**固定布局值结构**；1.x 如需新增 App 回调，须追加至外层带 `size` 的 `LnvAppDesc` 末尾或提供独立注册函数 |
| `LnvJob` | `core/job.h` | 按数组 `LnvJob *jobs, size_t count` 提交的轻量工作项（含侵入式链表指针 `next_`），不是虚表；数组元素布局在 1.0 永久冻结 |

### 2.4 D 组：`experimental` 模块中的宿主接口表（2 个，已有 `uint32_t size`）

- `LnvMediaReader`（`media.h`，按 `specs/1.0-stable-scope.md` OQ-3 为 `experimental`）：已有首字段 `uint32_t size`，已遵循 `LNV_DESC_HAS`，无需改动。
- `LnvGpuBackendInterface`（`backend/gpu.h`，按 OQ-5 为 `experimental`）：已有首字段 `uint32_t size`，不纳入 1.0 ABI 冻结。

### 2.5 E 组：含单个回调成员的 `Desc` 结构体（6 个，均已有 `uint32_t size`）

- `LnvAnimDesc`（`animation.h`，`stable`）、`LnvTimelineDesc`（`animation.h`，`experimental`）、`LnvAudioOutputDesc`（`audio.h`，`stable`）、`LnvLayoutInstantiateDesc`（`layout.h`，`stable`）、`LnvCommandDesc`（`ui.h`，`stable`）、`LnvBindingDesc`（`ui.h`，`stable`）——均已采用首字段 `uint32_t size`。

---

## 3. 演进机制与目标结构体定义（已定案：方案 A）

### 3.1 总体选型

采纳**方案 A（首字段 `uint32_t size` + `LNV_DESC_HAS`）**，放弃“按版本号查询函数表”方案：
- 与全仓 40+ 个 `Desc` 结构体及 A/D 组 8 个已有接口表 **100% 一致**；
- 静态常量表 `{ .size = sizeof(LnvAllocator), .alloc = ... }` 一行写完，C17 与 C++17 零样板；
- 1.0 必填字段零额外开销，1.1+ 追加可选字段仅一次 L1 整数比较；每个静态/上下文单例仅增加 8 字节（`uint32_t size` + 4 字节对齐填充），零堆分配增量。

### 3.2 六个结构体的目标定义（B 组 5 个接口表 + `LnvGlyphRasterDesc`）

```c
/* include/lunivect/core/alloc.h */
typedef struct LnvAllocator {
    uint32_t size; /* = sizeof(LnvAllocator) */
    void *(*alloc)(void *user, size_t size, size_t align);
    void *(*realloc)(void *user, void *ptr, size_t old_size, size_t new_size, size_t align);
    void (*free)(void *user, void *ptr, size_t size, size_t align);
    void *user;
} LnvAllocator;

/* include/lunivect/core/fs.h (OQ-1: callback `size` renamed to `file_size` before 1.0) */
typedef struct LnvFileSystem {
    uint32_t size; /* = sizeof(LnvFileSystem) */
    LnvResult (*open_read)(void *user, const char *path, LnvFile **out_file);
    LnvResult (*read)(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read);
    LnvResult (*file_size)(void *user, LnvFile *file, uint64_t *out_size);
    void (*close)(void *user, LnvFile *file);
    void *user;
    LnvResult (*map)(void *user, LnvFile *file, const void **out_data, uint64_t *out_size);
    void (*unmap)(void *user, const void *data, uint64_t size);
    LnvResult (*seek)(void *user, LnvFile *file, uint64_t offset);
} LnvFileSystem;

/* include/lunivect/core/job.h */
typedef struct LnvJobExecutor {
    uint32_t size; /* = sizeof(LnvJobExecutor) */
    LnvResult (*submit)(void *self, LnvJob *jobs, size_t count);
    bool (*help)(void *self);
    uint32_t concurrency;
    void *self;
} LnvJobExecutor;

/* include/lunivect/core/log.h */
typedef struct LnvLogSink {
    uint32_t size; /* = sizeof(LnvLogSink) */
    void (*write)(void *user, const LnvLogRecord *record);
    void *user;
    LnvLogLevel min_level;
} LnvLogSink;

/* include/lunivect/platform.h */
typedef struct LnvPlatformHostServices {
    uint32_t size; /* = sizeof(LnvPlatformHostServices) */
    void *user;
    LnvResult (*set_clipboard_text)(void *user, const char *utf8);
    LnvResult (*get_clipboard_text)(void *user, LnvStrBuf *out);
    LnvResult (*set_cursor)(void *user, uint32_t window_id, LnvSystemCursor cursor);
    LnvResult (*set_text_input)(void *user, uint32_t window_id, bool enabled, LnvRect caret);
} LnvPlatformHostServices;

/* include/lunivect/text.h (OQ-3: add `uint32_t size` before 1.0 for future glyph raster options) */
typedef struct LnvGlyphRasterDesc {
    uint32_t size;                   /* = sizeof(LnvGlyphRasterDesc) */
    float size_px;                   /* physical pixels; > 0 and <= 512 */
    uint32_t subpixel_x;             /* 0..3: x offset in quarter pixels (Text §4, Render2D cache key) */
    uint32_t synthesis;              /* LNV_FONT_SYNTHETIC_* from the glyph run */
    LnvGlyphRasterMode mode;
    LnvGlyphHinting hinting;         /* part of the Render2D cache key */
    /* Added for COLOR (T2-TEXT-02); ignored by GRAY. Zero-initialize for defaults. */
    LnvColor8 foreground;            /* COLR "current color": palette index 0xFFFF and foreground paints; straight alpha */
    uint32_t palette;                /* CPAL palette index; out of range means 0 */
} LnvGlyphRasterDesc;
```

**默认初始化助手（C17/C++17 通用）**：
- 提供零值+尺寸初始化内联函数（与 `lnv_context_desc_default()`、`lnv_app_desc_default()` 风格一致，避免宏魔法与 C++17 聚合初始化差异）：
  - `lnv_allocator_init()` / `lnv_file_system_init()` / `lnv_job_executor_init()` / `lnv_log_sink_init()` / `lnv_platform_host_services_init()` / `lnv_glyph_raster_desc_default()`（均 `LNV_INLINE`，返回全零且 `.size = (uint32_t)sizeof(T)` 的结构体）；
- 静态常量表与 C99 指定初始化器写法直接设置 `.size = (uint32_t)sizeof(T)`；
- 全部库内内置实现（`lnv_default_allocator()`、`lnv_native_file_system()`、`lnv_dir_fs_interface()`、`lnv_pak_as_file_system()`、`lnv_job_inline_executor()`、`lnv_job_pool_executor()`、`lnv_log_default_sink()`、`lnv_tracking_allocator_init()`）自动填入 `.size = (uint32_t)sizeof(T)`。

### 3.3 `size` 校验、最小尺寸与越界防护规则

1. **冻结的 1.0 最小合法尺寸常量（`LNV_*_SIZE_1_0`）**：
   - 在 `include/lunivect/core/base.h` 中定义 `LNV_SIZE_THROUGH(type, last_field)`（即 `offsetof(type, last_field) + sizeof(((const type *)0)->last_field)`），并由每个公共头文件为 6 个结构体各定义冻结的 1.0 基线常量（按最后一个 1.0 字段的末尾计算，1.1+ 在末尾追加字段时绝不改变）：
     - `LNV_ALLOCATOR_SIZE_1_0` = `((uint32_t)LNV_SIZE_THROUGH(LnvAllocator, user))`（`core/alloc.h`）
     - `LNV_FILE_SYSTEM_SIZE_1_0` = `((uint32_t)LNV_SIZE_THROUGH(LnvFileSystem, seek))`（`core/fs.h`）
     - `LNV_JOB_EXECUTOR_SIZE_1_0` = `((uint32_t)LNV_SIZE_THROUGH(LnvJobExecutor, self))`（`core/job.h`）
     - `LNV_LOG_SINK_SIZE_1_0` = `((uint32_t)LNV_SIZE_THROUGH(LnvLogSink, min_level))`（`core/log.h`；注：64 位平台上 `min_level` 后有 4 字节尾对齐填充，因此 `LNV_LOG_SINK_SIZE_1_0 == 28` 而 `sizeof(LnvLogSink) == 32`，1.1+ 若扩展 `LnvLogSink` 须确保新字段不落入 1.0 尾部填充字节内）
     - `LNV_PLATFORM_HOST_SERVICES_SIZE_1_0` = `((uint32_t)LNV_SIZE_THROUGH(LnvPlatformHostServices, set_text_input))`（`platform.h`）
     - `LNV_GLYPH_RASTER_DESC_SIZE_1_0` = `((uint32_t)LNV_SIZE_THROUGH(LnvGlyphRasterDesc, palette))`（`text.h`）
   - 全部校验（包括公共头文件中的内联函数与 `src/` 中的所有入口/热路径）**一律与上述冻结常量比较，严禁与 `sizeof(T)` 比较**（由 `tools/checks/check_repo.py` 规则 11 强制守卫；构造/初始化时填写 `.size = (uint32_t)sizeof(T)` 保持不变）。
   - 内部实现保留永久静态断言 `LNV_*_SIZE_1_0 <= sizeof(T)`；1.0 发布前另附一条仅限 1.0 基线的静态断言（无尾填充类型断言 `== sizeof(T)`，`LnvLogSink` 断言 `sizeof(T) - LNV_LOG_SINK_SIZE_1_0 < LNV_ALIGNOF(T)`），注释写明“仅 1.0 基线，1.1+ 追加字段时删除此断言，绝不修改 `LNV_*_SIZE_1_0` 常量”。
2. **`LnvResult` 入口严格拒绝非法 `size`**：
   - `lnv_context_create`：若 `desc->allocator != NULL`、`desc->fs != NULL`、`desc->log != NULL`、`desc->jobs != NULL`，逐一核对 `tbl->size >= LNV_*_SIZE_1_0` 及对应必填回调非空；失败时返回 `LNV_ERR_INVALID_ARGUMENT`（分配器非法时不调用其 `alloc`）。
   - `lnv_platform_create`（`host` 后端）：若 `desc->host != NULL`，核对 `desc->host->size >= LNV_PLATFORM_HOST_SERVICES_SIZE_1_0`，拷贝时按 `LNV_DESC_HAS` 逐字段读取到零初始化内部副本，绝不越界读取旧宿主结构。
   - `lnv_text_rasterize_glyph`：核对 `desc != NULL && desc->size >= LNV_GLYPH_RASTER_DESC_SIZE_1_0`，否则返回 `LNV_ERR_INVALID_ARGUMENT`。
   - 独立函数入口：`lnv_tracking_allocator_init`、`lnv_fs_read_all`、`lnv_fs_view_open`、`lnv_pak_open_fs`、`lnv_pak_builder_write_memory`、`lnv_job_submit`、`lnv_job_parallel_for`、`lnv_job_pool_create`、`lnv_log_ring_init`、`lnv_spsc_ring_init`、`lnv_mpmc_queue_init`、`lnv_pool_init`、`lnv_handle_table_init`、`lnv_thread_create` 等在调用自定义表前校验 `tbl->size >= LNV_*_SIZE_1_0`，非法返回 `LNV_ERR_INVALID_ARGUMENT`。
3. **非 `LnvResult` 热路径的零越界防护**：
   - `lnv_alloc` / `lnv_realloc` / `lnv_free`、`lnv_log_writev` / `lnv_log_write`、`lnv_job_group_wait` 遇到 `tbl->size < LNV_*_SIZE_1_0` 时：Debug 下触发 `LNV_ASSERT` 立即暴露漏填 `.size` 的编码错误；Release 下安全退化、绝不越界读取（`lnv_alloc`/`lnv_realloc` 返回 `NULL`，`lnv_free`/`lnv_log_write*`/`lnv_job_group_wait` 跳过调用）。
   - **重要契约（写入 `include/lunivect/core/alloc.h` 注释）**：Release 构建下若向 `lnv_free` 传入非法 `size` 的 `LnvAllocator`，`lnv_free` 为防止越界读会安全跳过释放并造成**静默内存泄漏**；调用方须确保自定义 `LnvAllocator` 正确填写 `.size = sizeof(LnvAllocator)`。
   - 任何 `1.1+` 新追加的可选回调必须通过 `LNV_DESC_HAS(tbl, Type, field) && tbl->field != NULL` 守护。
4. **前向兼容（`tbl->size > sizeof(Type)`）**：
   - 接受更大的 `size` 并忽略尾部未知字段，同时遵守 §4.2 的“可安全忽略”硬性规则。

---

## 4. Lunivect 1.0 C ABI 兼容规则（适用于全部 1.x 版本）

本节规则约束 `specs/1.0-stable-scope.md` 中定案的全部 **`@stability stable` 导出符号**（以 `schemas/api.schema.json` 为唯一事实来源；定案基线 695 项，计入 PR `#182` OQ-7 后 697 项）及相关公共类型，并将由 `T4S-ADR-01`（`ADR-0018`）与 `T4S-ABI-01` 转化为自动化 CI 门禁。

### 4.1 导出符号规则

- 在 `1.x`（`1.0.0` ≤ 版本 `< 2.0.0`）周期内，任何 `@stability stable` 符号**禁止删除、禁止改名、禁止修改参数数量/类型/顺序、禁止修改返回类型与调用约定**；
- 允许新增 `@stability stable` 或 `@stability experimental` 符号（次版本 `1.y.0` 递增）；
- 单个动态库 `Lunivect::Lunivect`（`LNV_BUILD_SHARED=ON`）在 Windows / Linux / macOS / Android 上仅允许导出 `LNV_API` 声明的 `lnv_*` 符号，禁止泄露任何第三方库或内部符号（由 `shared.exports` 守卫）。

### 4.2 公共结构体四分类与演进规则

| 类别 | 识别特征 | 代表类型 | 1.x 允许的变化 | 1.x 禁止的变化 |
|---|---|---|---|---|
| **① 带 `size` 输入/接口表结构** | 首字段为 `uint32_t size`，由调用方填 `sizeof(T)` 并以 `const T *` 传入 | `LnvContextDesc`、`LnvWindowDesc`、`LnvGlyphRasterDesc`、`LnvGpuRenderPassDesc`（RFC-0022 迁入）、`LnvGpuComputePipelineDesc`（RFC-0022 新增）、`LnvFileSystem`（`LnvDirFileSystem` 改为不透明创建/销毁）、`LnvJobExecutor`、`LnvLogSink`、`LnvPlatformHostServices`、`LnvUiHostServices`、`LnvWidgetCallbacks`、`LnvAppDesc`（`theme_options` 改为指针）等 | 仅允许在**末尾追加可安全忽略的可选字段**（见下文硬性规则），且旧程序不传（`size` 较小）或传零值时保持 1.0 语义；旧库必须接受更大的 `size` 并只读已知前缀 | 删除/重排/改类型/改对齐既有字段；要求新追加字段非零才工作；追加“被旧库忽略会导致行为错误”的字段 |
| **② 带 `size` 输出查询结构** | 首字段为 `uint32_t size`，由调用方先填 `sizeof(T)` 再以 `T *` 传入由库填写 | `LnvPlatformRawInputCaps`、`LnvGpuCaps`（RFC-0022 迁入）、`LnvRender2DStats`（A8 迁入；及未来 `1.x` 扩展查询结构） | 仅允许在**末尾追加字段**；库仅写入 `min(out->size, sizeof(T))` 字节，绝不触碰超出范围的尾部字节，并写回实际写入字节数 | 不检查 `out->size` 直接整结构 `memset`/`memcpy` 写越界，或对照 `sizeof(T)` 拒绝较小旧 `size` |
| **③ 固定布局值 / 输出 / 数组元素 / 值嵌入结构** | 无 `size` 字段（含纯值类型、按值嵌入外层结构的子结构、数组元素、只写 `void` 输出结构），或冻结不再增长的带 `size` 嵌入表 | `LnvAllocator`（2026-12-21 A1 定案冻结，`LnvTrackingAllocator` 仍按值内嵌）、`LnvRect`、`LnvEvent`、`LnvAppCallbacks`、`LnvPlatformCaps`、`LnvGpuBindGroupDesc`、`LnvPropertyDesc`、`LnvEventDesc`、`LnvJob`、`LnvAudioSpec`、`LnvAudioPosition` | **1.x 内完全冻结**（`sizeof`、`_Alignof`、所有成员 `offsetof` 零变化）；需新能力时新增函数（如 `_ex`）或独立的 ①/② 类带 `size` 结构体 | 追加任何字段、更改任何字段类型/顺序/数组长度 |
| **④ 不透明指针与生成式句柄** | 头文件仅前向声明 `typedef struct LnvFoo LnvFoo;` 或 `typedef struct LnvBar { uint64_t id; } LnvBar;` | `LnvContext *`、`LnvUi *`、`LnvNode`、`LnvGpuTexture`、`LnvAudioStream` | 不透明结构内部布局可任意演进；生成式句柄保持 8 字节，新对象从 `07-memory-and-lifetime.md` §1 空闲段分配新标签 | 改变句柄布局或复用已废弃对象标签 |

**第 ① 类结构体尾部追加的硬性“可安全忽略”规则（OQ-3 定案）**：
- `1.x` 往宿主接口表或 `Desc` 尾部追加的任何字段，都必须是**“被旧版本运行库忽略也安全”**的可选项，其默认语义必须等同于没有该字段（因为旧库遇到更大的 `size` 时会接受并忽略尾部未知字段）。
- 如果某个新能力在被旧库忽略时会导致静默行为错误、数据损坏或安全降级，**禁止**仅靠在结构体末尾追加字段来引入，而必须配一个**新函数**（旧库链接/加载期即发现缺失）或配一个**旧库会明确拒绝的标志位**（使旧库返回 `LNV_ERR_UNSUPPORTED` / `LNV_ERR_INVALID_ARGUMENT`）。

### 4.3 枚举与位标志规则

- 所有公共枚举与位标志均以定宽无符号整数 `typedef uint32_t LnvXxx;` + `#define LNV_XXX_... <N>u` 声明（绝不使用依赖编译器位宽的原生 C `enum` 作为结构体成员或参数）；对于超过 32 位的可扩展设备能力位掩码（如 `RFC-0022` 新增的 `LnvGpuFeatureFlags`），允许使用 `typedef uint64_t LnvXxx;` + `(1ULL << k)` 声明；
- `1.x` 仅允许追加新常量值/新标志位，**禁止修改、删除或复用既有数值**；
- 所有接收位标志的稳定函数遇到未知标志位必须返回 `LNV_ERR_INVALID_ARGUMENT` 或 `LNV_ERR_UNSUPPORTED`。

### 4.4 废弃标记（`LNV_DEPRECATED`）

在 `include/lunivect/config.h` 中定义跨编译器废弃宏（纯标准编译器属性，兼容 C17 与 C++17）：

```c
#if !defined(LNV_DEPRECATED)
#  if defined(LNV_DISABLE_DEPRECATION_WARNINGS)
#    define LNV_DEPRECATED(msg)
#  elif defined(LNV_COMPILER_MSVC)
#    define LNV_DEPRECATED(msg) __declspec(deprecated(msg))
#  elif defined(LNV_COMPILER_GNU_LIKE)
#    define LNV_DEPRECATED(msg) __attribute__((deprecated(msg)))
#  else
#    define LNV_DEPRECATED(msg)
#  endif
#endif
```

- 废弃规则：`1.0.0` 基线不含废弃符号；`1.x` 中若标记某 `stable` 符号为 `LNV_DEPRECATED("use lnv_... instead")`，该符号**必须至少保留至 `2.0.0` 主版本之前**，不得在任何 `1.y` 次版本删除。

### 4.5 `@stability experimental` 演进与晋升规则

- `specs/1.0-stable-scope.md` 中定案的 197 个 `experimental` 导出符号及其专用结构体可在 `1.x` 次版本按需调整，并在发行说明中明确标注；
- `experimental` 符号成熟后经架构师审查通过可晋升为 `@stability stable`，自晋升版本起纳入 `T4S-ABI-01` ABI 基线快照；
- 禁止任何 `@stability stable` 函数签名新增对 `@stability experimental` 类型的依赖（维持 `specs/1.0-stable-scope.md` §4 OQ-2/OQ-5 已确立的零反向引用不变式）。
- **1.0 冻结前过渡规则（2026-12-21 A6 定案）**：在 `TR-ABI-01` 完成 1.0 冻结前，允许 `stable` 结构体或回调表中出现**按成员标注 `@stability experimental`** 的尾部成员或可选槽位（如 `LnvEvent` 的联合体成员、`LnvPlatformHostServices` 的新槽位、`LnvAppDesc.prefs_flags`）。每个引用 `experimental` 类型的成员行必须显式带有 `@stability experimental` 注释（由 `tools/checks/check_abi.py` 强制核查）。被这些成员引用的 1.0 类型（`LnvClipboardItem`、`LnvSystemPrefs`、`LnvDragDesc`、`LnvTextInputConfig`、`LnvAppMenuItem` 等）在 `TR-ABI-01` 冻结评审时统一决定晋升为 `stable`；`1.0.0` 冻结后不再允许在 `stable` 聚合中新增未标注或指向 `experimental` 的成员。

---

## 5. 已定案的决策（OQ-1 – OQ-4）

以下决策由 Claude（首席架构师）于 2026-12-13 在 PR #178 正式定案并同步记入 `DECISIONS.md`：

- **总体方案：采纳方案 A。** B 组 5 个宿主接口表（`LnvAllocator`、`LnvFileSystem`、`LnvJobExecutor`、`LnvLogSink`、`LnvPlatformHostServices`）统一在首字段加 `uint32_t size`，沿用 `LNV_DESC_HAS`，与全仓 `Desc` 与已有 8 个接口表约定完全一致。
- **OQ-1（`LnvFileSystem::size` 重名）：采纳方案 A。** 1.0 冻结前将回调 `size` 改名为 `file_size`，首字段统一为 `uint32_t size`，改名写入 `docs/migration/0.x-to-1.0.md`。理由：保持全仓 100% 统一的 `.size` 命名与 `LNV_DESC_HAS` 复用。
- **OQ-2（1.0 最小合法尺寸 `MIN_SIZE_1_0`）：采纳方案 A。** `MIN_SIZE_1_0` 定为 `1.0.0` 完整的 `sizeof(T)`，以具名常量记录并加 `_Static_assert`。理由：1.0 之前不存在需要兼容的稳定旧二进制，无需允许半截构造。
- **OQ-3 第 1 点（前向更大的 `size`）：采纳方案 A + 硬性规则。** 旧库接受更大的 `size` 并忽略尾部未知字段；同时在 §4.2 强制规定：1.x 尾部追加的字段必须是“被旧库忽略也安全”的可选项，否则必须配新函数或旧库会拒绝的标志位（返回 `LNV_ERR_UNSUPPORTED` / `LNV_ERR_INVALID_ARGUMENT`）。
- **OQ-3 第 2 点（无 `size` 的 `Desc` 与 `Caps`）：混合定案。**
  - **`LnvGlyphRasterDesc` 在 1.0 前补上 `uint32_t size`（方案 B）**：它在 Phase 2 已扩展过一次（`foreground`/`palette`），文字渲染未来仍可能追加可变字体轴或子像素定位等选项，1.0 前补 `size` 成本低于日后加 `_ex`。
  - **`LnvGpuRenderPassDesc`、`LnvGpuBindGroupDesc`、`LnvGpuCaps`、`LnvPlatformCaps` 保持固定布局（方案 A）**（注：2026-12-14 扩大 1.0 范围至 Phase 5–7 后，`RFC-0022` 已按 `DECISIONS.md` 第（5）条在 1.0 冻结前将 `LnvGpuCaps` 迁至第 ② 类、将 `LnvGpuRenderPassDesc` 迁至第 ① 类；`LnvGpuBindGroupDesc` 与 `LnvPlatformCaps` 仍为第 ③ 类）。
- **OQ-4（非 `LnvResult` 热路径非法 `size` 行为）：采纳方案 A。** Debug 下 `LNV_ASSERT`，Release 下安全退化、绝不越界读取；并在 `include/lunivect/core/alloc.h` 注释中明确写明：Release 下向 `lnv_free` 传入非法 `size` 的分配器会安全跳过并导致静默泄漏。

---

## 6. 迁移影响与验证计划（在 `T4S-API-01` 落地）

本 RFC 转为 `Accepted` 并合并后，由 `T4S-API-01` 实施并补齐以下改动与自动化验证：

1. **全仓调用点更新**：
   - 为 `LnvAllocator`、`LnvFileSystem`（回调 `size` → `file_size`）、`LnvJobExecutor`、`LnvLogSink`、`LnvPlatformHostServices` 与 `LnvGlyphRasterDesc` 添加首字段 `uint32_t size` 与默认初始化内联函数；
   - 在 `include/lunivect/config.h` 新增 `LNV_DEPRECATED(msg)` 宏；
   - 在 `include/lunivect/core/alloc.h` 的 `lnv_free` 注释写明 Release 下非法 `size` 会静默泄漏的契约；
   - 同步更新 `src/`、`tests/`、`examples/`、`apps/`、`tools/` 全部字面量初始化点与 `SKILL.md` / `docs/api/` / `docs/migration/0.x-to-1.0.md`。
2. **宿主接口表与 `LnvGlyphRasterDesc` 版本演进单元测试（6 组，ASan+UBSan 全覆盖）**：
   - 正常 1.0 尺寸（`size == sizeof(T)`）与初始化助手均工作（覆盖 5 个接口表 + `LnvGlyphRasterDesc`）；
   - `size == 0` 被所有 `LnvResult` 入口（含 `lnv_text_rasterize_glyph`）以 `LNV_ERR_INVALID_ARGUMENT` 拒绝；
   - `size == MIN_SIZE_1_0 - 1`（过小尺寸）被拒绝且绝不解引用任何回调或越界读；
   - 模拟更小/旧尺寸或紧邻尾部红区（ASan），验证可选回调（`map`/`unmap`/`seek`、`help`、`set_text_input` 等）与 `LnvGlyphRasterDesc` 读取绝不越界；
   - 模拟前向更大尺寸（`struct { LnvFileSystem base; uintptr_t extra; }` 与 `struct { LnvGlyphRasterDesc base; uint64_t extra; }`），验证接受并忽略尾部未知字段；
   - `LNV_DEPRECATED` 在 MSVC / Clang / GCC 下 C17 与 C++17 双编译验证（含 `LNV_DISABLE_DEPRECATION_WARNINGS` 静默开关）。
3. **跨头 ABI 门禁衔接**：`T4S-ABI-01`（依据 `ADR-0018`）对 §4.2 第 ③ 类固定布局结构体与所有 `stable` 接口表及 `LnvGlyphRasterDesc` 的 1.0 字段生成编译期 `_Static_assert(sizeof/alignof/offsetof)` 回归测试，确保 1.x 零静默偏移。
