# 2026-12-22 — T5-OPUS-I: 异步图片提供器实现（RFC-0034）

## 范围与分支

- 任务：`T5-OPUS-I`（实现已定案的 `RFC-0034` / PR `#407`）。
- 分支：`neon/T5-OPUS-I-image-provider`，叠在 `neon/T5-OPUS-I-rfc-0034`（`34e2c3c6b`）之上，PR 目标分支设为 `neon/T5-OPUS-I-rfc-0034`（合并后脚本自动改回 `main`）。
- 公共头文件：`include/lunivect/image_provider.h`（`@stability experimental`）以及 `include/lunivect/core/base.h` 纯追加 `LNV_ERR_CANCELLED = -19`（匹配已定案 RFC-0034 §2 中 `LnvImageSchemeFetchFn` 与 `lnv_image_fetch_file` 的契约）。
- 新增/修改源码与构建文件：
  - `src/image/image_provider.c`
  - `src/image/image_fetch_file.c`（独立 TU，静态链接未显式注册时不链接进二进制）
  - `src/image/CMakeLists.txt`、`tools/amalgamate/amalgamate.py`、`tests/cpp/all_unity.cpp`
  - `tests/image/test_image_provider.c`、`tests/image/image_main.c`、`tests/CMakeLists.txt`
  - `benchmarks/image/bench_image_provider.c`、`benchmarks/CMakeLists.txt`
  - 重新生成：`docs/api/reference/README.md`、`docs/api/reference/image.md`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`

## 关键实现要点

- **Core 任务系统复用（`OQ-2 = B`）**：`desc->jobs == NULL` 时取 `lnv_context_jobs(ctx)`；仅在执行器为 `lnv_job_inline_executor()` 时于首次缓存未命中惰性创建私有 `LnvJobPool`（创建失败直接由 `request` 返回，不写入失败缓存）。提供器自维护 3 优先级 LIFO 待办队列，提交的拉取作业在途不超过 `concurrency`；`destroy` 通过 `submitting_count` 屏障 + `lnv_job_group_wait` 干净等待所有工作作业结束。
- **无锁 `on_ready` 通知**：就绪队列由空变为非空时释放 `p->mu` 后再调用一次 `on_ready`，避免 AB-BA 死锁；`destroy` 返回后绝不再调用。
- **失败缓存白名单**：仅缓存可重复确定性错误（`LNV_ERR_NOT_FOUND`、`LNV_ERR_ACCESS_DENIED`、`LNV_ERR_INVALID_DATA`、`LNV_ERR_UNSUPPORTED`、`LNV_ERR_LIMIT_EXCEEDED`，上限 1024 条按 LRU 淘汰）。`LNV_ERR_CANCELLED`、`LNV_ERR_OUT_OF_MEMORY`、`LNV_ERR_IO` 及惰性建池失败永不进入失败缓存。
- **解码峰值内存预算与缩放质量**：解码前先经 `lnv_image_info` 检查 `decode_limits` 与估算 RGBA8 字节数；并发解码不超过 `max_decode_bytes`（默认 128 MiB），单张超限等待 `active_decode_bytes == 0` 后独占解码。缩放全程先预乘 Alpha 再做 2× box + bilinear（sRGB 编码值），按 `output_alpha` 输出；精确尺寸且 `STRAIGHT` 时跳过预乘往返避免精度损失。
- **分桶与精确结果语义**：`<= 64` 按 8、`65..256` 按 32、`> 256` 按 64 向上取整（`LNV_IMAGE_REQUEST_EXACT_SIZE` 跳过）；每次 `request` 返回唯一 `req_id`，除立即命中外恰好产生 1 个终态结果（排队淘汰的 `LOW` 报 `CANCELLED`）。
- **失效与零开销**：`invalidate(uri)` 移除该 URI 全部尺寸与失败记录，已 pin 像素有效至 `release`，在途作业完成后仍向对应 waiter 送达一次结果但不回填缓存；`lnv_img_job_find_locked_` 跳过已标记 `invalidated` 的在途作业以免新请求误去重到旧作业。

## 验证证据

- **Windows Debug (`win-msvc-debug`, `/W4 /WX`)**：`lnv_image_tests.exe image_provider` **23/23 passed**（含 #1–#9 与决定 A/B/C 全部回归）。
- **C++17 语法与编译**：`src/image/image_provider.c`、`src/image/image_fetch_file.c`（MSVC `/Zs /TP /std:c++17 /W4 /WX`）通过（exit 0）；`tests/cpp/all_unity.cpp` 此前亦通过。
- **Amalgamation 可复现性**：`python tools/amalgamate/amalgamate.py --profile full --check-reproducible` → `two runs are identical (2519 files)`。
- **ABI / 仓库检查**：`check_abi.py --check` 通过（`719 baseline functions, 1071 baseline constants, 289 experimental types (0 back-references)`）；`check_repo.py`（配 `LNV_DXC` 与 `LNV_SPIRV_CROSS`）通过（`Repository checks passed.`，exit 0）。
- **WSL Clang ASan + UBSan**（`-std=c17 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wcast-qual -Wformat=2 -Wundef -Werror`，`detect_leaks=1`）：**23/23 passed**（0 leaks / 0 UB；同步修复 `test_image_provider.c:1959` `-Wcast-qual`）。
- **WSL Clang TSan**（同严格警告标志，`halt_on_error=1:second_deadlock_stack=1`）：**23/23 passed**（0 data races / 0 lock-order inversions）。
- **Release 基准（`bench-image-provider --count 1000 --target 256`，1024×1024 JPEG → 256×256）**：
  - 改动前（2× 整数 box + bilinear）：`total_ms=3160.55`、`images_per_sec=316.40`、`max_poll_ready_us=48.70`
  - 改动后（逐轴面积平均，`double` 边界 + 无分支 `float` 内部循环）：`total_ms=3319.27`、`images_per_sec=301.27`、`max_poll_ready_us=34.50`（`completed=1000`、`failed=0`、`evicted=744`）。
- **Release 体积证明（前版提交 `647689e90` Linux Clang `-O2 -ffunction-sections -fdata-sections -Wl,--gc-sections`）**：
  - `min_old`（无 `image_provider.c` / `image_fetch_file.c`）：`16016 B`（stripped `14512 B`）
  - `min_new_no_prov`：`16016 B`（stripped `14512 B`）— **+0 B**，link map 中 `lnv_image_provider_create` = `0`、`lnv_image_fetch_file` = `0`。
  - `min_prov_no_file`：`348192 B`（stripped `310040 B`），link map 中 `lnv_image_fetch_file` = `0`。
  - `min_prov_with_file`：`348408 B`（stripped `310040 B`），link map 中 `lnv_image_fetch_file` = `3`。

## Round 066 审查修复摘要

- **阻塞问题 1–9**：
  1. `image_fetch_file.c` 按 `sz + 1u` 释放 `lnv_fs_read_all` 缓冲（含取消与 `sz == 0` 分支），并返回精确 `sz` 字节拷贝。
  2. `lnv_img_job_find_locked_` 跳过 `cancel_flag != 0` 的已取消在途作业，防止重新请求误挂接到已取消作业。
  3. 预分配 `LnvImgReadyNode_` 经 `lnv_img_ready_enqueue_node_locked_` 转移所有权；worker 与 owner 线程（`cancel`、满队列淘汰、`out_immediate == NULL` 缓存/失败命中）在锁外由空变非空一律触发一次 `on_ready`。
  4. `lnv_img_reserve_pull_jobs_locked_` 改为检查 `(active_pull_jobs - active_workers) < queued_count`。
  5. `create` 校验 `exec->size >= LNV_JOB_EXECUTOR_SIZE_1_0`；`lnv_img_submit_reserved_` 返回 `LnvResult`；`!job->started && active_pull_jobs == 0u` 时撤销入队并返回错误；worker 续提失败时在当前 worker 循环取作业。
  6. `LnvImgWaiter_::prealloc_ready` 在 `request` 中预分配，入队阶段不再分配内存。
  7. `lnv_img_compute_dims_` 先在 `double` 中算宽高，超 `max_target_dim` 时按同一比例等比缩小。
  8. 从 `lnv_img_is_cacheable_error_` 移除 `LNV_ERR_ACCESS_DENIED`（同步更新头文件、RFC-0034 与 `failure_cache_allowlist`）。
  9. `tests/CMakeLists.txt:1232` 补充 `include/lunivect/image_provider.h` 供 `shared.exports` 校验。
- **架构决定 A / B / C**（已同步写入 `docs/rfc/0034-async-image-provider.md` 与 `DECISIONS.md`）：
  - **A**：空→非空统一锁外通知（含 owner 入队）；头文件警示回调仅唤醒 UI，严禁重入提供器。
  - **B**：`jobs == NULL` 一律惰性创建私有 `LnvJobPool`，不再借用 `lnv_context_jobs(ctx)`。
  - **C**：缩小改为逐轴面积平均、放大仍为双线性，逐行处理 `O(dw)` 临时缓冲。
- **其余审查项**：默认线程数 `min(4, max(1, cpu/2))`（基于 `lnv_cpu_info()`）；`cancel` 后重算共享排队作业优先级；`out_immediate == NULL` 缓存命中传播 `from_cache = true`；头文件提醒 `cover` 分桶裁剪与 `EXACT_SIZE`；RFC-0034 修正 scheme 首字符规则 `[a-z]`；补齐解码峰值、销毁等待、淘汰、清失败缓存、失效不回填与 cover/contain 测试；更新 `TASKS.md` 与 `docs/status/feature-matrix.md`。

## 未在本机验证 / 提醒审查者

- 本 PR 仅在 Windows MSVC 与 WSL Linux Clang 上验证；macOS、Android 与共享库 ABI 导出由 CI 作业覆盖。
- 请审查者确认在 `include/lunivect/core/base.h` 纯追加 `LNV_ERR_CANCELLED = -19`（匹配已定案 RFC-0034 §2 中的错误码契约，未变更已有结果码 `0..-18`）。
- 后续待办：若需在 UI 控件中直接接入异步图片渲染，可按 RFC-0034 §5 在独立 PR 增加可选 UI 适配器（本 PR 未修改 `UI` / `Render2D`）。

## Round 070 审查修复摘要（`a009d8d7e` → 本次提交）

- **阻塞 1（执行器拒绝提交时的释放后读取与滞留请求）**：`lnv_image_provider_request` 提交返回错误后不再解引用旧 `job` / `waiter` 指针，改为加锁按 `id` 重新查找等待者；`active_pull_jobs == 0u` 时安全撤销唯一未启动作业，并对队列中其余未启动作业逐个以 `FAILED(sr)`（复用 `prealloc_ready`，零分配）终态送达并在锁外通知 `on_ready`。worker 续提被拒且原 `slot` 被占时改为查找任意空闲 `slot` 继续循环。未在 `lnv_img_reserve_pull_jobs_locked_` 中减去 `submitting_count`。
- **阻塞 2（`cover` + `max_target_dim` 比例失真）**：`lnv_image_provider_request` 在 `fit_mode == 1u` 且宽高均 `> 0` 且超 `max_target_dim` 时，先按同一系数等比缩至 `max_target_dim` 以内，再执行分桶 / `EXACT_SIZE`。
- **阻塞 3（`reg_oom_no_lost_terminal_results`）**：将 `lnv_tracking_allocator_fail_after(&tr, -1)` 移至收结果循环之后并将 `poll_until_` 超时缩短为 50 ms。在旧代码 `647689e90` 上稳定失败（`lost=108`），在当前代码上通过（`lost=0`）。
- **前 4 条变异测试补齐**：
  - `image_provider.reg_worker_resubmit_reject_loops`（worker 续提被拒后继续循环）
  - `image_provider.reg_destroy_waits_external_executor`（显式传入 `desc->jobs` 时 `destroy` 等待 `lnv_job_group_wait`）
  - `image_provider.reg_decision_a_evict_failhit_cancel_lock`（满队列淘汰通知、失败缓存命中通知、`cancel` 锁外调用 `on_ready`）
  - `image_provider.reg_upscale_interp_and_cover_portrait`（X/Y 双向放大插值与竖图 `cover` 纵向中心偏移）
- **面积平均优化（`lnv_img_resample_row_x_`）**：非负坐标去掉 `floor()`，中间整像素改用 `uint32_t` 累加；新旧交替 8 次中位数（Windows Release）：`3469.66 ms` → `3203.62 ms`（`-7.67%`），`max_diff=0/1/0/0/0 /255` 不变。
- **注释与临时目录**：更新 `src/image/image_provider.c` 第 1773 行（决策 B）与 `include/lunivect/image_provider.h:51`（默认私有池仅 `min(4, cpu/2)` 线程）；`reg_fetch_file_tracking_alloc` 在 Windows 上改用 `GetTempPathA` 并于结束时清理。
- **未补测试的其余变异项记录**（审查列出的 12 处中除前 4 条与 2 处无需补外）：`lnv_image_fetch_file` 取消分支与空文件分支以错误大小释放。
- **根目录遗留目录核查**：`D:/Project/Lunivect/lnv_img_reg1_51924` 与 `lnv_img_reg1_55004` 内各含一个 332 字节的 `t.png`（非空），未代为删除，留待负责人处理。
