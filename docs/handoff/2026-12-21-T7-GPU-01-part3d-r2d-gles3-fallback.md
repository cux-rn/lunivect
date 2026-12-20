# 交接：T7-GPU-01 Part 3d（`ClipTable` 收敛、Render2D GLES3 基准/黄金图、桌面 `AUTO` 回退、`is_embedded` 缓存失效）

- **日期**：2026-12-21
- **任务**：`T7-GPU-01`（Phase 7 / Part 3d，按 PR #334 审查意见推进）
- **分支**：`neon/T7-GPU-01-part3d-r2d-gles3-fallback`（基于 `origin/main` `78caf15db`）
- **状态**：`in progress`（Windows RTX 4070 GL 3.3 Core 与 Linux Mesa llvmpipe GL 3.3 Core 上 Render2D GLES3 全场景 Golden、开关缓存基准、桌面 `AUTO` 回退与 `is_embedded` 缓存失效已验证；**尚未在真实 Android 平板上测量 Render2D GLES3 帧时间与缓存收益，`feature-matrix.md` 与 `TASKS.md` 继续保持不写"Android 回退可用"**；`Render3D` GLES3 Golden、背景模糊与 `gpu_gles3.h` 宿主导入公开头留待后续 PR）

## 交付内容

1. **`ClipTable` 收敛至 `<= 16384 B` 并重新生成 Render2D 着色器**
   - `src/render2d/render2d_internal.h`、`src/render2d/render2d.c`、`src/render2d/shaders/render2d.hlsl`、`src/render2d/shaders/render2d_yuv.hlsl`、`include/lunivect/shaders/render2d_custom.hlsli`：将 `ClipTable` 从 `256 * 80 = 20480 B`（`255` 条可用）收敛为 `192 * 80 = 15360 B`（`191` 条可用，`float4[960]`，256 字节对齐，满足 GLES 3.0 最低 `GL_MAX_UNIFORM_BLOCK_SIZE = 16384 B`）。
   - 使用锁定工具链（`DXC 1.9.2609` + `SPIRV-Cross vulkan-sdk-1.4.363.0`）重新生成 `src/render2d/shaders/generated/render2d.h`、`render2d_yuv.h` 与 `tests/render2d/shaders/generated/r2d_test_custom.h`。
   - `python tools/checks/check_repo.py` 全量通过（含全部 9 组着色器逐字节校验）。

2. **桌面端 `LNV_GPU_BACKEND_AUTO` 回退（`ADR-0020` §3.1）**
   - `src/gpu/common/device.c`、`src/gpu/common/gpu_internal.h`：新增可单测纯函数 `lnv_gpu_desktop_auto_candidates_()`。
     - Windows：`D3D11 → D3D12 → Vulkan → GL 3.3 Core`（按编入后端依次尝试，每次失败用 `LNV_LOG_WARNF` 记录原因后回退）；
     - Linux：`Vulkan → GL 3.3 Core / GLES 3.0`（同上，回退成功时清除旧 `last_error`）；
     - Apple：`Metal`；
     - Android：保持既有 API >= 29 与保守黑名单 → GLES3 逻辑不变。

3. **`gles3.c` 的 `is_embedded` 赋值、建删资源缓存失效与缓存禁用开关**
   - `src/gpu/gles3/gles3.c`、`src/gpu/gles3/gles3_gl_defs.h`：
     - `lnv_gpu_gles3_backend_create_()` 中赋值 `d->is_embedded = (import != NULL);`；
     - 在 `gles3_buffer_create_`、`gles3_upload_buffer_create_`、`gles3_upload_flush_`、`gles3_buffer_destroy_`、`gles3_buffer_read_`、`gles3_texture_create_`、`gles3_texture_destroy_`、`gles3_sampler_create_`、`gles3_sampler_destroy_`、`gles3_shader_create_`、`gles3_shader_destroy_`、`gles3_pipeline_create_`、`gles3_pipeline_destroy_` 的 `gles3_ensure_current_(d)` 之后增加 `if (d->is_embedded) gles3_sc_invalidate_all_(d);`；
     - 读取 `LNV_GLES3_DISABLE_CACHE`（MSVC 使用 `_dupenv_s` 零 C4996 警告）并在 `gles3_execute_` 命令循环内禁用缓存以支持开关缓存对照测量；新增内部测试钩子 `lnv_gles3_set_embedded_for_test_()`、`lnv_gles3_set_cache_enabled_for_test_()`。
   - **实测修复（Windows NVIDIA GL 3.3 Core）**：`golden.gles3.r2d_all_{100,125,150,200}` 在缓存开启时所有渐变单元空白（`r2d_all_100` 相对 D3D11 差异 `2953 px`），设 `LNV_GLES3_DISABLE_CACHE=1` 或二分 `memset(d->scache.units, 0, ...)` 后降为 `0 px`。实测轨迹显示 `gles3_upload_subimage_` 在 `unit 0` 执行 `TexSubImage2D` 后解绑 `0`，随后 `unit 1..11` 命中缓存未走 `glActiveTexture`；在 `gles3_sc_bind_texture_` 缓存命中分支补入 `gles3_sc_active_texture_(d, unit)` 后（零额外 `glBindTexture`），全部 4 个 DPI `r2d_all_*` 相对 D3D11 差异均降为 `0 px`。

4. **`bench-render2d --backend gles3` 与 24 张 `golden.gles3.*` 黄金图**
   - `benchmarks/render2d/bench_render2d.c`、`benchmarks/CMakeLists.txt`：接入 `--backend gles3` 与 `LNV_GPU_GLES3` 构建条件。
   - `tests/CMakeLists.txt`、`tests/golden/golden_main.c`、`tests/golden/golden_scenes.c`、`tests/golden/golden_render2d.c`：接入 `LNV_GOLDEN_GLES3`（8 个基础场景 + 16 个 Render2D 场景：`r2d_all_*`、`r2d_v2_*`、`r2d_text_*`、`r2d_color_text_*`）。
   - `tests/golden/ref/gles3/*.png`（24 张）：由 WSL `Lunivect-CI`（Mesa llvmpipe）生成并人工核验（23/24 张相对 `vulkan` `diff>2 = 0 px`，`r2d_v2_125` 为 `1 px` / `max_diff = 6/255`）。
   - `tests/gpu/test_gles3.c`：新增 `gpu.gles3.desktop_auto_fallback_order` 与 `gpu.gles3.embedded_cache_invalidation_and_disable_switch`。

## 验证结果

- **仓库与着色器检查**：`python tools/checks/check_repo.py`（`LNV_DXC 1.9.2609`、`LNV_SPIRV_CROSS vulkan-sdk-1.4.363.0`）exit 0。
- **Windows MSVC（`LNV_GPU_GLES3=ON`，`-DLNV_WARNINGS_AS_ERRORS=ON`，NVIDIA GeForce RTX 4070 GL 3.3 Core）**：
  - `lnv_all_cpp_unity`、`lnv_gpu_tests`、`lnv_render2d_tests`、`lnv_golden_tests`、`bench-render2d` 零警告通过；
  - `gpu.gles3.*` 全量通过（含新增 2 项）；
  - `render2d.d3d11.*` + `render2d.d3d12.*` 全量通过（`render2d.vulkan.*` 因本机无 lavapipe 跳过/失败）；
  - `golden.d3d11.*` + `golden.d3d12.*`：**98 tests, 0 failed**（全部 0 像素差异）；
  - `golden.gles3.*`（临时目录，未覆盖 `ref/gles3`）：**24 tests, 0 failed**，`r2d_all_{100,125,150,200}` 相对 D3D11 均为 `0 px` 差异，`r2d_text_125` `2 px`，`r2d_v2_125` `1 px`；
  - `bench-render2d --backend gles3 --frames 20 --warmup 5`：
    - 缓存开启：`batches=10 instances=17000 upload_bytes=2176032 steady_allocs=0 record_p50_ms=4.5393 batch_submit_p50_ms=0.7540 total_p50_ms=5.3224`；
    - 缓存关闭（`LNV_GLES3_DISABLE_CACHE=1`）：`steady_allocs=0 record_p50_ms=4.4436 batch_submit_p50_ms=0.7327 total_p50_ms=5.1689`（修复 `active_texture` 前的基线数据；桌面驱动 10 批次下差异在噪声内）。
- **Linux（WSL `Lunivect-CI`，`linux-gcc-release`，`-DLNV_WARNINGS_AS_ERRORS=ON`，Xvfb Mesa llvmpipe）**：
  - `gpu.gles3.*`：**37 tests, 0 failed**（`timing` 按预期 SKIP）；
  - `golden.gles3.*`（对照提交的 `tests/golden/ref/gles3/*.png`）：**24 tests, 0 failed**，全部 `largest difference 0/255`；
  - `golden.vulkan`（`r2d_all_100`、`r2d_v2_100`、`r2d_text_100`、`r2d_color_text_100`、`ui_widgets_pro_100`）：**5 tests, 0 failed**，`0 px` 差异；
  - `lnv_all_cpp_unity`：零警告；
  - `liblunivect.so` 实测 `VK_ICD_FILENAMES=/nonexistent/icd.json` 触发 `LNV_GPU_BACKEND_AUTO`：`LNV_LOG_WARNF` 记录 Vulkan 不可用并成功回退至 `gles3`（`backend=5`, `warnings=2`, `shader_format=6`, `software=1`）；
  - `bench-render2d --backend gles3 --software --frames 10 --warmup 2`：
    - 缓存开启：`steady_allocs=2 record_p50_ms=2.2497 batch_submit_p50_ms=27.7645 total_p50_ms=30.6996`；
    - 缓存关闭：`steady_allocs=2 record_p50_ms=2.3158 batch_submit_p50_ms=25.2715 total_p50_ms=31.4186`。

## 未测试与后续待办

- **Android 平板实机未测**：尚未在真实 Android 设备上跑 `golden.gles3.r2d_*` 与 `bench-render2d --backend gles3` 开关缓存帧时间对比；在此之前不更新 `feature-matrix.md` / `TASKS.md` 为"Android 回退可用"。
- **Mesa llvmpipe `steady_allocs=2`**：Linux 软件 GL 下每帧有 2 次堆分配（Windows RTX 4070 为 `0`），待后续定位来源。
- **Render3D GLES3 与背景模糊**：未在本 PR 覆盖。
- **`gpu_gles3.h` 宿主上下文导入公开接口与示例**：未在本 PR 覆盖（`is_embedded` 当前仅在 `import != NULL` 及内部测试钩子下启用）。
- **macOS / iOS**：GLES3 在 Apple 平台禁用，未测试。
