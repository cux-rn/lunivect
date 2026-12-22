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

- **Windows Debug (`win-msvc-debug`, `/W4 /WX`)**：`lnv_image_tests.exe` **18/18 passed**（含 `LNV_CONTEXT_TRACK_ALLOCATIONS | LNV_CONTEXT_PANIC_ON_LEAK | LNV_CONTEXT_CHECK_THREAD`、`on_ready` AB-BA 死锁 2s 看门狗、URI/scheme 边界、沙箱 `lnv_image_fetch_file`、失败缓存白名单与惰性建池失败不缓存、`invalidate` 在途不回填等）。
- **C++17 Unity**：`tests/cpp/all_unity.cpp`（`LNV_UNITY_IMAGE=1`，MSVC `/std:c++17 /W4 /WX`）编译通过（exit 0）。
- **Amalgamation 可复现性**：`python tools/amalgamate/amalgamate.py --profile full --check-reproducible` → `two runs are identical (2519 files)`。
- **ABI / 仓库检查**：`check_abi.py --check` 通过（719 baseline functions / 1070 baseline constants / 289 experimental types / 0 back-references）；`check_repo.py` 仅报本机未安装 DXC 导致的 9 个 shader 生成器检查项。
- **WSL Clang ASan + UBSan**（`-std=c17 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wcast-qual -Wformat=2 -Wundef -Werror`，`detect_leaks=1`）：**18/18 passed**（0 leaks / 0 UB）。
- **WSL Clang TSan**（同严格警告标志，`halt_on_error=1:second_deadlock_stack=1`）：**18/18 passed**（0 data races / 0 lock-order inversions）。
- **CI 中运行 ASan/TSan 的作业名**：`image.provider` 注册于 `tests/CMakeLists.txt` 且带 `LABELS "unit"`；CI 中由 `Linux linux-clang-asan` 和 `Linux linux-clang-tsan`（执行 `ctest --preset ... -LE conformance`）运行。
- **Release 基准（`bench-image-provider --count 1000 --target 256`，1024×1024 基线 YCbCr 4:4:4 JPEG，38420 B/张）**：
  - `total_ms=2856.76`、`images_per_sec=350.05`、`max_poll_ready_us=48.30`、`completed=1000`、`failed=0`、`cache_misses=1000`、`evicted=744`。
- **Release 体积证明（Linux Clang `-O2 -ffunction-sections -fdata-sections -Wl,--gc-sections`）**：
  - `min_old`（无 `image_provider.c` / `image_fetch_file.c`）：`16016 B`（stripped `14512 B`，`.text=1415 B`，`.data=592 B`，`.bss=8 B`）
  - `min_new_no_prov`（链接含新文件的 `libimg_new.a`，不调用 `provider`）：`16016 B`（stripped `14512 B`，`.text=1415 B`，`.data=592 B`，`.bss=8 B`）— **+0 B**，link map 中 `lnv_image_provider_create` = `0`、`lnv_image_fetch_file` = `0`。
  - `min_prov_no_file`（调用 `lnv_image_provider_create/destroy`，未注册 `lnv_image_fetch_file`）：`348192 B`（stripped `310040 B`，`.text=297326 B`），link map 中 `lnv_image_fetch_file` = `0`。
  - `min_prov_with_file`（显式注册 `lnv_image_fetch_file`）：`348408 B`（stripped `310040 B`，`.text=300350 B`），link map 中 `lnv_image_fetch_file` = `3`（反证）。

## 未在本机验证 / 提醒审查者

- 本 PR 仅在 Windows MSVC 与 WSL Linux Clang 上验证；macOS、Android 与共享库 ABI 导出由 CI 作业覆盖。
- 请审查者确认在 `include/lunivect/core/base.h` 纯追加 `LNV_ERR_CANCELLED = -19`（匹配已定案 RFC-0034 §2 中的错误码契约，未变更已有结果码 `0..-18`）。
- 后续待办：若需在 UI 控件中直接接入异步图片渲染，可按 RFC-0034 §5 在独立 PR 增加可选 UI 适配器（本 PR 未修改 `UI` / `Render2D`）。
