# 交接：T7-GPU-01 Part 2（3b：GLES 3.0 / GL 3.3 Core 着色器、管线、渲染通道、交换链与设备恢复）

- **日期**：2026-12-20
- **任务**：`T7-GPU-01`（Phase 7 / 第 2 部分：着色器编译与反射、图形管线、命令录制与执行、MSAA resolve、交换链、设备恢复、全部 16 项通用 `gpu_render` 测试）
- **分支**：`neon/T7-GPU-01-part2-gles3-render`（叠在 `#326` / `neon/T7-GPU-01-part1-gles3-core` 之上）
- **状态**：`in progress`（Part 2/4 完成并通过 Windows / Linux / 双安卓真机验证；后续 Part 3c 接 Render2D/UI Golden 与 Android `AUTO` 回退，Part 3d 接 Render3D 子集、`gpu_gles3.h` 与外部视频纹理）

## 交付内容

1. **通用着色器格式注册（`src/gpu/common/resources.c`）**
   - `lnv_gpu_shader_format_name_` 与 `lnv_gpu_shader_magic_ok_` 补齐 `LNV_GPU_SHADER_FORMAT_GLSL_ES3` / `LNV_GPU_SHADER_FORMAT_GLSL_330`（校验 `#version ` 头）。
2. **着色器、反射、管线与绘制执行（`src/gpu/gles3/gles3.c`、`gles3_gl_defs.h`、`gles3_loader.c`）**
   - `gles3_shader_create_` / `gles3_pipeline_create_`：编译 GLSL ES 300 / GLSL 330 着色器，为仅深度通道（`fs == NULL`）按需编译空片元着色器，通过保存的 `LnvGpuShaderBinding` 按 `(stage, kind, slot)` 精确映射 `lnv_vb<slot>` / `lnv_fb<slot>` UBO 槽位与 `lnv_s_<v|f>_t<tex>_s<smp>` 组合采样器（不把 HLSL 寄存器槽位误当成绑定组内 `binding` 编号），并自动反射 `u_lnv_ndc_fix`。
   - `gles3_execute_`：完整渲染通道（多颜色附件 + 深度/模板、单帧 FBO 与加载/清屏、MSAA `glRenderbufferStorageMultisample` 附件并在通道结束时通过 `glBlitFramebuffer` 关闭裁剪测试后执行 resolve）、动态状态（视口/裁剪/混合常数/模板参考值）、顶点属性与 `first_instance` 偏移模拟、`draw` / `draw_indexed`（支持 `base_vertex`）、离屏 FBO Y 轴翻转与正反面绕序镜像（`u_lnv_ndc_fix.x = -1`，零 CPU 读回行翻转）以及默认 FBO 0 交换链非翻转路径。
   - 实机驱动发现与修复：
     - OpenGL ES 上仅有 `GL_EXT_texture_format_BGRA8888` 而无 `GL_EXT_texture_storage` / `GL_APPLE_texture_format_BGRA8888` 时（Adreno 750 / 650 实机），`GL_BGRA8_EXT` 不合法于 `glTexStorage2D` 且不保证可渲染；拆分 `has_bgra8_storage`，无扩展时仅上报 `SAMPLED | FILTERABLE` 并走 `glTexImage2D(GL_BGRA_EXT)`。
     - OpenGL ES 读回 `BGRA8_UNORM` 时 `glReadPixels(GL_RGBA)` 后在 CPU 侧交换 R/B 通道。
     - `CUBE_ARRAY` 在 1.0 GLES3 后端未开放，移除能力位声明。
3. **三平台交换链与设备恢复（`gles3_wgl.c` / `gles3_egl.c` / `gles3_glx.c` / `gles3.c`）**
   - WGL（`HWND`）、EGL（`ANativeWindow` / X11 / Wayland `libwayland-egl.so.1` 动态加载，优先 `PBUFFER|WINDOW` 配置）、GLX（`Window`）交换链创建/缩放/获取/呈现。
   - `gles3_device_release_` / `gles3_device_recreate_` 支持模拟设备丢失与整代重建。
4. **测试与功能矩阵（`tests/gpu/{render_fx.c,test_render.c,gpu_main.c,test_gles3.c}`、`docs/status/feature-matrix.md`）**
   - 接入全部 16 项通用渲染测试 `gpu.gles3.*`（`clear`、`uniform_quad`、`texture`、`indexed_scissor_blend`、`gpu_uniforms_and_copies`、`frames`、`cull_winding`、`texture_array`、`timing`、`shader_format_pruning`、`depth_and_reverse_z`、`stencil_mask`、`shadow_depth_only_and_pcf`、`msaa_resolve`、`cube_and_copy_texture`、`compute_and_indirect`），其中 `t_frames` 改为按 `BGRA8_UNORM` 渲染目标能力位回退至 `RGBA8_UNORM`。
   - 新增 `gpu.gles3.first_instance_base_vertex_and_recovery` 测试 `first_instance`、`base_vertex` 与设备丢失恢复闭环。
   - 移除 `docs/status/feature-matrix.md` 中 Part 1 临时登记的 3 条 `LNV_ERR_NOT_IMPLEMENTED`。

## 验证结果

- **Windows（NVIDIA GeForce RTX 4070，Desktop GL 3.3 Core）**：
  - `win-msvc-debug`：`lnv_gpu_tests gpu.gles3` **22/22 PASS**（`timing` 按预期 SKIP），`gpu.d3d11.frames` PASS，`lnv_all_cpp_unity` 编译通过。
  - `win-clang-debug`（LLVM 21）：`lnv_gpu_tests gpu.gles3` **22/22 PASS**，`lnv_all_cpp_unity` 编译通过。
- **Linux（WSL `Lunivect-CI`，Mesa `llvmpipe` OpenGL ES 3.2）**：
  - `linux-gcc-release`：`lnv_gpu_tests gpu.gles3` **22/22 PASS**，`lnv_all_cpp_unity` 编译通过，`check_repo.py` 通过。
  - `linux-clang-asan`（ASan + LSan + UBSan）：`lnv_gpu_tests gpu.gles3` **22/22 PASS**，零泄漏。
  - `linux-clang-tsan`：`lnv_gpu_tests gpu.gles3` **22/22 PASS**。
- **Android 实机（`android-arm64-release`，OpenGL ES 3.2）**：
  - Adreno 750（Android 16）：`lnv_gpu_tests gpu.gles3` **22/22 PASS**。
  - Adreno 650（Android 13）：`lnv_gpu_tests gpu.gles3` **22/22 PASS**。
  - ARM Mali / Imagination PowerVR：未测试（无设备）。

## 后续步骤

- Part 3c：收缩 `render2d.hlsl` `ClipTable` 至 `<= 16384 B`、接入 Render2D/UI GLES3 Golden、在 Android 13（Adreno 650）实机运行 Render2D Golden，并补齐 Android `AUTO` 从不支持 Vulkan 回退至 GLES 3.0 及日志。
- Part 3d：Render3D 支持子集、`include/lunivect/gpu_gles3.h` 与 `examples/embed-gles3/`、amalgamation 与 Android 外部视频纹理。
