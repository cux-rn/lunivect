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

## 审查修复（PR #327 评论 8 项，2026-12-20）

1. **真实交换链像素测试**：新增 `gpu.gles3.swapchain_render_and_depth_msaa` 与 `gpu.gles3.swapchain_wayland_mismatch`，使用非对称图样覆盖清屏、视口、裁剪、`gl_FragCoord.y`、深度测试（含直绘 FBO 0 后升格）、4× MSAA resolve、缩放、销毁重建、双窗口并发及不兼容窗口拒绝（Windows 隐藏 `HWND`、Android `AImageReader` 动态加载 `libmediandk.so`、Linux X11 `XGetImage` 与 Weston Wayland `wl_display` 错配）。
2. **`u_lnv_ndc_fix` 契约统一**：`gles3_apply_pipeline_` 在 FBO 0 上将 `w` 设为实测表面高度，并按 `GL_ZERO_TO_ONE` 启用状态设置 `(y_flip, 1, 0, h)` 或 `(y_flip, 2, -1, h)`。
3. **混合交换链路径**：单颜色无深度无 resolve 直绘 FBO 0；遇深度、MRT 或 MSAA resolve 时惰性分配 `sc->backing_tex`（先将本帧已直绘内容 Y 翻转升格至 `backing_tex`），呈现前 Y 翻转 blit 回 FBO 0（关闭裁剪测试）。
4. **实测表面尺寸与错误区分**：通过 `eglQuerySurface` / `GetClientRect` / `glXQueryDrawable`（`XGetGeometry` 回退）读取实际表面高度；`EGL_CONTEXT_LOST` 报 `DEVICE_LOST`，`EGL_BAD_SURFACE`/`BAD_NATIVE_WINDOW`/`BAD_ALLOC` 报 `BUSY`。
5. **健壮性与 GPU 复位检测**：请求 EGL/WGL/GLX robustness 扩展，在 `end_frame`/`wait_frame` 检查 `glGetGraphicsResetStatus*`，不可用时记录日志，`glFenceSync == NULL` 报 `DEVICE_LOST`。
6. **创建期预绑定、sRGB 与 VSync**：WGL/GLX 创建期在错误保护下试绑窗口，sRGB 通过真实扩展创建否则关闭能力位返回 `UNSUPPORTED`，Wayland 错配 `wl_display` 返回 `UNSUPPORTED`；三平台显式设置交换间隔 1。
7. **Linux Xvfb / Mesa GLX / EGL 实测修复**：
   - 增加 `has_window_surface` 标记：当 Xvfb 缺乏 DRI3 导致 EGL 回退为 surfaceless 时，在 `DISPLAY` 可用且无 `WAYLAND_DISPLAY` 场景下先销毁/解绑 EGL（避免 GLVND `BadAccess`），再创建桌面 GL 3.3 Core GLX 上下文。
   - `gles3_glx.c` 改用 GLX 1.3 `glXCreateWindow` / `glXDestroyWindow` 创建真实 `GLXWindow`（修复 Mesa llvmpipe 在 `glXMakeContextCurrent` 切至 pbuffer 再切回后丢失 FBO 0 后缓冲内容的问题），并在调用 `glXCreateWindow` 前先执行 `XGetGeometry` 校验窗口存在性（规避 Mesa 在 `BadWindow` 错误路径的客户端 68 字节泄漏）。
   - `gles3_egl.c` 三处错误分支改为先保存 `eglGetError()` 再调用 `gles3_egl_destroy_()`（修复 ASan 捕获的释放后使用）。
   - `gles3.c` 在 FBO 0 结束通道、升格与呈现前执行 `glFlush()`。

## 验证结果

- **Windows（NVIDIA GeForce RTX 4070，Desktop GL 3.3 Core）**：
  - `win-msvc-debug`：`lnv_gpu_tests gpu.gles3` **25/25 PASS**（含 Win32 `HWND` 交换链像素测试；`timing` 按预期 SKIP），`lnv_all_cpp_unity` 编译通过。
  - `win-clang-debug`（LLVM 21）：`lnv_gpu_tests gpu.gles3` **25/25 PASS**，`lnv_all_cpp_unity` 编译通过。
- **Linux（WSL `Lunivect-CI`，Mesa `llvmpipe`）**：
  - `linux-gcc-release`（Xvfb GLX 3.3 Core）：`lnv_gpu_tests gpu.gles3` **27/27 PASS**，`lnv_all_cpp_unity` 编译通过。
  - Weston headless（`WAYLAND_DISPLAY` 错配）：`gpu.gles3.swapchain_wayland_mismatch` **1/1 PASS**。
  - `linux-clang-asan`（ASan + LSan + UBSan，Xvfb GLX）：`lnv_gpu_tests gpu.gles3` **27/27 PASS**，零泄漏。
  - `linux-clang-tsan`（Xvfb GLX）：仅 `eglGetDisplay` 内部 `libxcb.so.1`（`xcb_disconnect` / `xcb_prefetch_extension_data`）出现一条外部库告警，无 Lunivect 帧。
- **Android 实机（`android-arm64-release`，OpenGL ES 3.2）**：
  - Adreno 750（Android 16）：`lnv_gpu_tests gpu.gles3` **25/25 PASS**（含 `AImageReader` 交换链像素测试）。
  - Adreno 650（Android 13）：`lnv_gpu_tests gpu.gles3` **25/25 PASS**（含 `AImageReader` 交换链像素测试）。
  - ARM Mali / Imagination PowerVR：未测试（无设备）。

## 后续步骤

- Part 3c：收缩 `render2d.hlsl` `ClipTable` 至 `<= 16384 B`、接入 Render2D/UI GLES3 Golden、在 Android 13（Adreno 650）实机运行 Render2D Golden，并补齐 Android `AUTO` 从不支持 Vulkan 回退至 GLES 3.0 及日志。
- Part 3d：Render3D 支持子集、`include/lunivect/gpu_gles3.h` 与 `examples/embed-gles3/`、amalgamation 与 Android 外部视频纹理。
