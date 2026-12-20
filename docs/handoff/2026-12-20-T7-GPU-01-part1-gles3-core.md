# 交接：2026-12-20 `T7-GPU-01` Part 1（3a）：GLES 3.0 / GL 3.3 共用后端地基与 `shaderc` GLSL 输出

- 任务：`T7-GPU-01`（Part 1 / 3a，严格遵循已接受的 `ADR-0020` 与 `RFC-0027`）
- 分支：`neon/T7-GPU-01-part1-gles3-core`
- 公共 API 变更：按 `ADR-0020` OQ-1/OQ-2 与 `RFC-0027` §1 在 `include/lunivect/gpu.h` 纯增量追加 3 个枚举常量（`LNV_GPU_BACKEND_GLES3 = 5u`、`LNV_GPU_SHADER_GLSL_ES3 = 6u`、`LNV_GPU_SHADER_GLSL_330 = 7u`）；`check_abi.py --check` 零破坏通过；`docs/api/reference/` 已同步。

## 1. 本 PR 实现范围（3a）

1. **`tools/shaderc/shaderc.py` + 全部 10 份内置着色器头重新生成**：
   - 复用已锁定 `DXC 1.9.2609` + `SPIRV-Cross (vulkan-sdk-1.4.363.0)` 生成 `GLSL ES 300`（`#version 300 es`）与 `GLSL 330 core`（`#version 330 core`）；
   - 按 `ADR-0020` §4.2 确定性重命名：UBO 块 `lnv_vb<slot>` / `lnv_fb<slot>`、合并图像采样器 `lnv_s_<v|f>_t<tex>_s<smp>`（无采样器纹理为 `s255`）、跨阶段变量 `lnv_v<location>`（消除 ESSL 300 名称失配）；
   - 按 `ADR-0020` §4.3 注入 `u_lnv_ndc_fix`（VS 通过 `lnv_vs_main_()` 包装兼容早返回，FS 仅在使用 `gl_FragCoord` 时注入）；
   - 计算着色器与含存储资源/立方体贴图数组的着色器诚实跳过，不输出伪 GLSL；
   - 按平台开关裁剪体积（`LNV_GPU_HAS_GLES3_ES` / `LNV_GPU_HAS_GLES3_330`）；`test_shaderc.py` 新增 `GlslOutputTest`（40/40 PASS）。
2. **动态加载器与严格版本/上限拒绝（`src/gpu/gles3/gles3_gl_defs.h`、`gles3_loader.c`）**：
   - 零外部头文件与库依赖（无 `glad`/`glew`）；
   - 拒绝 ES < 3.0、桌面 GL < 3.3、非 Core Profile、`MAX_UNIFORM_BLOCK_SIZE < 16384`、`MAX_VERTEX_ATTRIBS < 16`、`MAX_COLOR_ATTACHMENTS < 4`、`MAX_DRAW_BUFFERS < 4`、`MAX_TEXTURE_IMAGE_UNITS < 16`、不整除 256 的 UBO 偏移对齐与缺失必需核心入口（`gpu.gles3.loader_version_and_limit_rejection` 全覆盖）。
3. **三平台零链接离屏上下文创建**：
   - `gles3_egl.c`（Android / Linux：`dlopen` `libEGL`/`libGLESv3`/`libGLESv2`，支持 `EGL_MESA_platform_surfaceless` 无头 Mesa llvmpipe 与 `EGL_KHR_surfaceless_context` / 1×1 Pbuffer）；
   - `gles3_glx.c`（Linux X11 GL 3.3 Core 回退：`dlopen` `libGL.so.1`/`libX11.so.6`）；
   - `gles3_wgl.c`（Windows GL 3.3 Core：`LoadLibraryExW(L"opengl32.dll", ..., LOAD_LIBRARY_SEARCH_SYSTEM32)` 防 DLL 劫持，无 `WGL_ARB_create_context_profile` 时如实返回 `LNV_ERR_UNSUPPORTED`）；
   - Apple 平台显式传 `-DLNV_GPU_GLES3=ON` 时 CMake 配置期直接 `FATAL_ERROR` 拒绝（`ADR-0020` §2.1）。
4. **RHI 核心资源与命令（`src/gpu/gles3/gles3.c`）**：
   - 诚实上报 `caps` 与 `format_features`（`COMPUTE`/`STORAGE`/`INDIRECT` 恒为 0，`R32_UINT` 无 `FILTERABLE`/`BLENDABLE`/`MSAA_RESOLVE`，`BGRA8_SRGB` 在 ES 为 0）；
   - 缓冲创建/每帧上传环 `upload_flush`/`COPY_BUFFER`/`buffer_read`；
   - 纹理 `2D` / `2D_ARRAY` / `CUBE` / 多级 Mip / MSAA 渲染缓冲、`COPY_BUFFER_TO_TEXTURE`、`COPY_TEXTURE_TO_BUFFER`（ES3 下对 1/2 通道格式走安全 4 通道 `glReadPixels` 重打包，避免移动驱动 `GL_INVALID_OPERATION`）、`COPY_TEXTURE`（`glBlitFramebuffer`）、采样器与 `BEGIN_PASS`/`END_PASS` 清屏（含 `R32_UINT` 整数清屏）；
   - `glFenceSync` 每帧完成追踪；
   - 着色器/管线/绘制留 Part 2（3b），在 `docs/status/feature-matrix.md` 如实登记 `LNV_ERR_NOT_IMPLEMENTED`。

## 2. 实测验证结果

- **Android 16 手机（SM8650 / Adreno 750）**：`gpu.gles3` **5/5 PASSED**（真实 OpenGL ES 3.2 上下文）。
- **Android 13 平板（SM8250 / Adreno 650，此前不支持 Vulkan 动态渲染的机型）**：`gpu.gles3` **5/5 PASSED**（真实 OpenGL ES 3.2 上下文，成功跑通清屏、缓冲/纹理上传回读、2D_ARRAY/CUBE/R8/RG8/R32_UINT）。
- **Windows（NVIDIA RTX 4070 Laptop WGL OpenGL 3.3 Core）**：`win-msvc-debug` 与 `win-clang-debug`（LLVM 21）`gpu.gles3` **5/5 PASSED**，`lnv_all_cpp_unity`（C++17）与 `lnv_header_cpp` 通过。
- **Linux（WSL `Lunivect-CI` Mesa llvmpipe 无头 EGL）**：`linux-gcc-release` 与 `linux-clang-asan` `gpu.gles3` **5/5 PASSED**，`check_repo.py` 通过。
- **ARM Mali 与 Imagination PowerVR 真机**：**未测试**。
- **后续 Part 2（3b）**：基于本分支叠放实现着色器编译、管线链接与反射绑定、绘制（含 `first_instance` 模拟与 `base_vertex`）、MSAA resolve、交换链、设备丢失恢复及通用 `gpu.render.gles3` 套件。
