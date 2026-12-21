# 交接：T7-GPU-01 Part 3d（`ClipTable` 收敛、Render2D GLES3 基准/黄金图、桌面 `AUTO` 回退、`is_embedded` 缓存失效）

- **日期**：2026-12-21
- **任务**：`T7-GPU-01`（Phase 7 / Part 3d，按 PR #334 审查意见推进）
- **分支**：`neon/T7-GPU-01-part3d-r2d-gles3-fallback`（基于 `origin/main` `78caf15db`）
- **状态**：`in progress`（按审查意见修订：修复状态缓存命中未切活动纹理单元的自身错误、恢复 RFC-0022 `ClipTable` 203 项 / `16,320 B`、增加自定义着色器 `FrameParams`/`ClipTable` 尺寸校验、`golden.gles3.*` 在无 GL 3.3 环境跳过并由 Linux CI 通过 `LNV_TEST_GLES3_REQUIRED=1` 强制运行、补入 Claude 的 Adreno 650/750 实机结果到 `feature-matrix.md` 并登记 `KI-296`；`Render3D` GLES3、背景模糊与 `gpu_gles3.h` 宿主导入公开头留待后续 PR）

## 交付内容

1. **`ClipTable` 恢复为 RFC-0022 的 `203` 项（`16,320 B`）并校验旧自定义着色器**
   - `src/render2d/render2d_internal.h`、`src/render2d/render2d.c`、`src/render2d/shaders/render2d.hlsl`、`src/render2d/shaders/render2d_yuv.hlsl`、`include/lunivect/shaders/render2d_custom.hlsli`：将 `ClipTable` 恢复为 RFC-0022 规定的 `204 * 80 = 16,320 B`（`203` 条可用，`float4[1020]`，16 字节对齐，满足 GLES 3.0 最低 `GL_MAX_UNIFORM_BLOCK_SIZE = 16,384 B`；256 字节对齐只约束绑定偏移）。
   - `src/render2d/render2d.c`（`lnv_render2d_shader_create`）与 `include/lunivect/render2d.h`：校验反射绑定中 `FrameParams` `(0,0)` 与 `ClipTable` `(0,1)` 的 `min_size`（说明：模板中 `FrameParams` 仍为 `32 B`，实际变化的是 `ClipTable` = `LNV_R2D_CLIP_BUF_BYTES = 16,320 B`，此处同时校验两者），不一致则返回 `LNV_ERR_INVALID_ARGUMENT` 并提示用新头文件重新编译；在 `tests/render2d/test_render2d.c` 补入针对 `15360`、`20480` 与错误 `FrameParams` 尺寸的回归测试。
   - 使用锁定工具链（`DXC 1.9.2609` + `SPIRV-Cross vulkan-sdk-1.4.363.0`）重新生成 `src/render2d/shaders/generated/render2d.h`、`render2d_yuv.h` 与 `tests/render2d/shaders/generated/r2d_test_custom.h` 并刷新 `docs/api/reference/render2d.md`。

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
   - **根因更正（状态缓存自身错误，非 NVIDIA 驱动问题）**：此前误归因于 NVIDIA 驱动；Claude 在两块高通 Adreno 650/750 上去掉 `gles3_sc_bind_texture_` 缓存命中分支里的 `gles3_sc_active_texture_(d, unit)` 后复现了完全一致的像素错误（`r2d_all_100` `2953 px`、`r2d_all_125` `4550 px`）。真实原因是缓存命中直接返回时未切换 `GL_ACTIVE_TEXTURE`，导致紧接着的 `TexSubImage2D` / `TexParameteri` 作用于先前停留的纹理单元。保留该行修复，更正注释与交接记录，并在 `tests/gpu/test_gles3.c` 新增直接回归测试 `gpu.gles3.state_cache_active_texture_on_hit`（双向覆盖单元 0/1）。

4. **`bench-render2d --backend gles3` 与 24 张 `golden.gles3.*` 黄金图**
   - `benchmarks/render2d/bench_render2d.c`、`benchmarks/CMakeLists.txt`：接入 `--backend gles3` 与 `LNV_GPU_GLES3` 构建条件。
   - `tests/CMakeLists.txt`、`tests/golden/golden_main.c`、`tests/golden/golden_scenes.c`、`tests/golden/golden_render2d.c`：接入 `LNV_GOLDEN_GLES3`（8 个基础场景 + 16 个 Render2D 场景：`r2d_all_*`、`r2d_v2_*`、`r2d_text_*`、`r2d_color_text_*`）。
   - `tests/golden/ref/gles3/*.png`（24 张）：由 WSL `Lunivect-CI`（Mesa llvmpipe）生成并人工核验（23/24 张相对 `vulkan` `diff>2 = 0 px`，`r2d_v2_125` 为 `1 px` / `max_diff = 6/255`）。
   - `tests/gpu/test_gles3.c`：新增 `gpu.gles3.desktop_auto_fallback_order`、`gpu.gles3.embedded_cache_invalidation_and_disable_switch` 与 `gpu.gles3.state_cache_active_texture_on_hit`。
   - `tests/golden/golden_scenes.c` 与 `tests/golden/golden_render2d.c`：无 OpenGL 3.3 Core / GLES 3.0 上下文（`LNV_ERR_UNSUPPORTED`，如无 GPU 的 Windows CI）时显式打印 `SKIP`；Linux CI（`.github/workflows/ci.yml`）设置 `LNV_TEST_GLES3_REQUIRED=1`，确保 Mesa llvmpipe 下不得悄悄跳过。
   - **Android 真机结果（Claude，2026-12-21）**：Adreno 750 / Android 16 与 Adreno 650 / Android 13 上 `gpu.gles3` 均 `33/33`、`golden.gles3` 均 `24/24`（开关状态缓存均全过，Adreno 750 零像素超容差）；10 批次下 `bench-render2d --backend gles3 --frames 300` 开缓存 19.4/20.5/20.7 ms，关缓存 20.8/20.9 ms（收益 < 3%，另有一次 11.5 ms 系 CPU 升频）。已据此更新 `docs/status/feature-matrix.md`。

## 验证结果

- **仓库与着色器检查**：`python tools/checks/check_repo.py`（`LNV_DXC 1.9.2609`、`LNV_SPIRV_CROSS vulkan-sdk-1.4.363.0`）exit 0；`python tools/known_issues.py check` 通过（226 entries）。
- **Windows（`win-msvc-gles3` + `win-clang-gles3`，`-DLNV_WARNINGS_AS_ERRORS=ON`，NVIDIA GeForce RTX 4070 GL 3.3 Core）**：
  - `gpu.gles3.state_cache_active_texture_on_hit` 反向验证：临时移除缓存命中分支中的 `gles3_sc_active_texture_(d, unit)` 后稳定失败（2 checks failed，写入错误纹理单元）；恢复后 `gpu.gles3.*` 34/34 通过。
  - `render2d.d3d11.*` 20/20、`render2d.d3d12.*` 20/20（含新增旧自定义着色器 `15360`/`20480` `ClipTable` 与 `16` `FrameParams` 拒载测试）、`lnv_all_cpp_unity` 通过。
  - `golden.gles3.*`：未设 `LNV_GOLDEN_HARDWARE=1` 时因仅检测到硬件渲染器而返回 `LNV_ERR_UNSUPPORTED`，按预期显式 `SKIP`（24/24）；设 `LNV_TEST_GLES3_REQUIRED=1` 时 `golden.gles3.clear` 失败（exit 1）；设 `LNV_GOLDEN_HARDWARE=1` 时 RTX 4070 上 24/24 通过（23/24 为 0 px 超容差，`r2d_all_200` 为 2/102 px，max_diff 3/255）。
- **Linux（WSL `Lunivect-CI`，`-DLNV_WARNINGS_AS_ERRORS=ON`，Xvfb Mesa llvmpipe，设 `LNV_TEST_GLES3_REQUIRED=1`）**：
  - `linux-gcc-release`：`gpu.gles3.*` 38/38、`golden.gles3.*` 24/24（全部 `0/255`）、`render2d.vulkan.*` 20/20、`lnv_all_cpp_unity` 通过；
  - `linux-clang-asan`（ASan + LSan + UBSan）：`gpu.gles3.*` 38/38、`golden.gles3.*` 24/24（全部 `0/255`）、`render2d.vulkan.*` 20/20 通过；
  - `bench-render2d --backend gles3 --software --frames 10 --warmup 2`（先前基线）：缓存开启与关闭均为 `steady_allocs=2`（已登记 `KI-296`）。

## 未测试与后续待办

- **Mesa llvmpipe `steady_allocs=2`（`KI-296`）**：Linux 软件 GL 下每帧有 2 次堆分配（Windows RTX 4070 为 `0`），已登记 `docs/known-issues/KI-296.md`，原因未查。
- **Render3D GLES3 与背景模糊**：未在本 PR 覆盖。
- **`gpu_gles3.h` 宿主上下文导入公开接口与示例**：未在本 PR 覆盖（`is_embedded` 当前仅在 `import != NULL` 及内部测试钩子下启用）。
- **macOS / iOS**：GLES3 在 Apple 平台禁用，未测试。
