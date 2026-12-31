# ADR-0020: OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用兼容后端与着色器策略

- 状态：**Accepted（2026-12-15，Claude，PR #264；OQ-1–OQ-4 均采用方案 A）**
- 日期：2026-12-15
- 提出：Neon
- 审查者：Claude（首席架构师）
- 关联任务 / ADR / RFC：`T7-ADR-01`、`T7-GPU-01`、`T4S-GPU-01`（PR #216）、`RFC-0022`（PR #218/#226/#244）、`ADR-0003`、`ADR-0019`、`docs/rendering/04-backend-fit-d3d12-gles3.md`、`docs/architecture/00-requirements-review.md`（R-13）、`docs/tasks/phase5-7-taskbook.md`（§2 第 3 项、§4.3）

---

## 1. 背景与前提

按负责人 2026-12-14 决定（`DECISIONS.md`、`ROADMAP.md`），Lunivect 1.0 纳入 Phase 7（移动端适配、低端设备兼容与 **OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用兼容后端**）：

- `T4S-GPU-01`（PR #216，`docs/rendering/04-backend-fit-d3d12-gles3.md`）已完成 `gpu.h` 全量适配审查，识别出 B-01 至 B-10 阻塞/澄清项；
- `RFC-0022`（PR #218/#244）及 `T6-GPU-01` 第 1 部分（PR #226）已落地 `lnv_gpu_device_format_features`（B-01）、`lnv_gpu_swapchain_format`（B-02）、内部化 `*_COUNT` 哨兵宏（B-03）、`LnvGpuCaps` 可扩展输出结构体（B-07 方案 C）与全量能力位；
- 在进入 `T7-GPU-01` 实现之前，本 ADR 必须定案 5 件事：
  1. GLES 3.0 与桌面 GL 3.3 共用实现的代码边界、加载器策略与不支持版本拒绝规则（macOS 禁用 GL）；
  2. Android 上 Vulkan 不可靠驱动回退至 GLES 3.0 的选择与黑名单策略；
  3. `tools/shaderc` 经 SPIRV-Cross 生成 GLSL ES 300 / GLSL 330 core 的离线产物格式、合并图像采样器命名映射与默认帧缓冲/FBO 二态 Y 翻转（及深度裁剪修补）策略；
  4. 逐项列出缺少的功能分别通过哪些 `RFC-0022` 能力位报告，严禁伪装支持；
  5. `include/lunivect/gpu_gles3.h` 嵌入宿主 GL 状态保存/恢复契约（对齐 R-13 与 `gpu_d3d11.h`）。

---

## 2. 决策 1：GLES 3.0 与桌面 GL 3.3 共用实现边界、加载器与版本拒绝

### 2.1 编译开关、平台禁令与公共枚举

1. **CMake 开关 `LNV_GPU_GLES3`**：
   - **Apple 平台（macOS / iOS）强制 `OFF`**：Apple 自 macOS 10.14 废弃 OpenGL 且仅提供原生 Metal（`ADR-0012`）；在 Apple 平台显式传入 `-DLNV_GPU_GLES3=ON` 须由 CMake 配置期直接报错拒绝；
   - Android 默认 `ON`（作为低端机与 Vulkan 回退基线）；Linux / Windows 可独立开关（CI 中开启以覆盖桌面 GL 3.3 Core 与 Mesa llvmpipe/softpipe/EGL 路径，关闭时纳入零链接正反证守卫，不编入 GLSL 内置着色器）。
2. **新增公共枚举（按 `RFC-0022` B-03 纯增量，不破坏 1.0 ABI）**：
   - `LnvGpuBackend`：新增 **`LNV_GPU_BACKEND_GLES3 = 5u`**（涵盖 GLES 3.0+ 与桌面 GL 3.3 Core 共用兼容后端；命名见 §7 **OQ-1**）；
   - `LnvGpuShaderFormat`：新增 **`LNV_GPU_SHADER_GLSL_ES3 = 6u`**（`#version 300 es`）与 **`LNV_GPU_SHADER_GLSL_330 = 7u`**（`#version 330 core`，拆分理由见 §4.1 与 §7 **OQ-2**）。

### 2.2 代码边界（~95% 共用核 + 极薄窗口上下文适配层）

OpenGL ES 3.0 与桌面 OpenGL 3.3 Core 共享几乎全部现代管线原语（VAO、UBO、`glTexStorage2D`/`3D`、`glBindSampler`、`glDraw*Instanced`、`glVertexAttribDivisor`、FBO/`glBlitFramebuffer`、`glFenceSync`、PBO）。目录划分为：

| 文件（`src/gpu/gles3/`） | 职责 | 平台差异隔离 |
|---|---|---|
| `gles3.c`（共用核） | 全部 RHI SPI 实现：命令流回放、本地 GL 状态镜像缓存、FBO 哈希缓存、`first_instance` 属性偏移模拟、PBO 异步回读与非 `RGBA8` 格式解包、`glFenceSync` 帧完成追踪、上下文丢失检测与恢复、嵌入状态保存/恢复 | 运行时仅根据 `d->is_es` 布尔值区分极少数差异（如 `GL_FRAMEBUFFER_SRGB` 仅桌面 GL、默认浮点渲染目标/BGRA/norm16/timer 扩展名差异、`glInvalidateFramebuffer` 桌面需 `GL_ARB_invalidate_subdata` / GL 4.3 否则降为 no-op） |
| `gles3_loader.c` | 零外部依赖的函数指针表（约 120 个 GL/GLES3 入口），统一走回调 `get_proc_address` 加载，不引入 `glad`/`glew` | 仅需 MIT/Apache-2.0 Khronos 头文件（`KHR/khrplatform.h`、`GLES3/gl3.h`、`GL/glcorearb.h` 最小子集，无运行时库依赖） |
| `gles3_egl.c` | EGL 1.4/1.5 上下文与 `EGLSurface` 生命周期（含 `EGL_KHR_surfaceless_context` 或 1×1 Pbuffer、`EGL_EXT_create_context_robustness`） | Android（`ANativeWindow`）、Linux Wayland（`wl_egl_window`）/ X11、以及可选 Windows ANGLE |
| `gles3_wgl.c` | WGL Core 3.3 上下文（`WGL_ARB_create_context_profile` + `WGL_EXT_swap_control`），`opengl32.dll` 经 `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` 防 DLL 劫持（对齐 `KI-066`） | Windows 桌面 GL 3.3 Core（含无 Vulkan 环境的开发机与 CI） |
| `gles3_glx.c` | GLX Core 3.3 上下文（`GLX_ARB_create_context_profile` + `GLX_EXT_swap_control`），在 Linux X11 无 EGL 时回退 | Linux X11（CI Xvfb + Mesa llvmpipe） |

*(注：`LNV_GPU_DEVICE_SOFTWARE` 在 Linux CI 上通过 Mesa `LIBGL_ALWAYS_SOFTWARE=1` 或 llvmpipe 渲染器识别；若驱动 `GL_RENDERER` 含 `llvmpipe`/`softpipe`/`SwiftShader`/`Microsoft GDI` 则 `caps.software = true`。)*

### 2.3 不支持版本的严格拒绝规则

设备创建与嵌入导入均须在上下文首次绑定后查询 `GL_MAJOR_VERSION`、`GL_MINOR_VERSION`（以及桌面 GL 的 `GL_CONTEXT_PROFILE_MASK`）并严格校验：

1. **ES 上下文**：必须 **`OpenGL ES >= 3.0`**；任何 OpenGL ES 1.x / 2.0 上下文直接拒绝并返回 `LNV_ERR_UNSUPPORTED`（绝不静默降级至 ES 2.0）；
2. **桌面 GL 上下文**：必须 **`OpenGL >= 3.3` 且为 `GL_CONTEXT_CORE_PROFILE_BIT`**；拒绝 GL 1.x / 2.x / 3.0–3.2 以及未启用 Core Profile 的兼容上下文（避免默认 VAO 0 与旧固定管线状态污染）；
3. **必备基线能力校验**：
   - `GL_MAX_UNIFORM_BLOCK_SIZE >= 16384`（16 KiB，与 `RFC-0022` §2.5 收敛后的 `ClipTable` 16,320 B 对齐）；
   - `GL_MAX_VERTEX_ATTRIBS >= 16`、`GL_MAX_COLOR_ATTACHMENTS >= 4`、`GL_MAX_DRAW_BUFFERS >= 4`、`GL_MAX_TEXTURE_IMAGE_UNITS >= 16`；
   - `GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT` 必须 `<= 256` 且为 256 的约数（即 `1/2/4/8/16/32/64/128/256`；对不合规范的极旧驱动直接返回 `LNV_ERR_UNSUPPORTED`，见 `04-backend-fit-d3d12-gles3.md` §3.5）。
4. **核心缺失函数指针**：上述约 120 个核心入口中任一必需函数加载为 `NULL` 时，返回 `LNV_ERR_UNSUPPORTED`。

---

## 3. 决策 2：Android Vulkan 不可靠驱动回退至 GLES 3.0 的选择与黑名单策略

### 3.1 `LNV_GPU_BACKEND_AUTO` 选择优先级

| 平台 | `LNV_GPU_BACKEND_AUTO` 选择顺序 | 显式指定 `VULKAN` / `GLES3` |
|---|---|---|
| **Windows** | D3D11 → D3D12（若 D3D11 关）→ Vulkan → GL 3.3 Core（仅当启用 `LNV_GPU_GLES3` 且前三者均不可用） | 严格按请求创建，不静默回退 |
| **Linux** | Vulkan → GL 3.3 Core / GLES 3.0（仅当无可用 Vulkan 设备且启用 `LNV_GPU_GLES3`） | 严格按请求创建，不静默回退 |
| **macOS / iOS** | Metal（唯一后端） | `GLES3` 恒返回 `LNV_ERR_UNSUPPORTED` |
| **Android** | **Vulkan（通过 API 门槛、核心能力与驱动黑名单） → GLES 3.0** | 显式请求 `VULKAN` **绕过黑名单**（仅校验最低必需能力），便于开发者强制实测或验证新固件；显式请求 `GLES3` 直接走 GLES 3.0 |

### 3.2 Android Vulkan 回退与黑名单规则（见 §7 **OQ-3**）

在 Android 平台且 `desc->backend == LNV_GPU_BACKEND_AUTO` 时，按以下顺序判定是否启用 Vulkan：

1. **Android API 级别门槛**：默认要求 **`android_get_device_api_level() >= 29`**（Android 10+）；API 26–28 上大量早期移动 Vulkan 1.0/1.1 驱动在 `vkCreateSwapchainKHR`、同步信号量与内存导入存在已知严重缺陷，直接回退 GLES 3.0 并记录 `LNV_LOG_INFOF`。
2. **Vulkan 核心必需能力**：必须满足 `Vulkan >= 1.1`、`VK_KHR_dynamic_rendering`（或 1.3 核心）与 `maxUniformBufferRange >= 65536`；不满足（例如仅有 Vulkan 1.0 或缺少 `VK_KHR_dynamic_rendering` 的老旧 SoC）立即回退 GLES 3.0。
3. **保守已知缺陷驱动黑名单**（维护为 `src/gpu/common/` 只读数据表，仅命中确凿已知故障的旧驱动，**绝不**大范围封杀整家 GPU 厂商）：
   - 匹配字段：`vendorID`、`deviceName` 前缀（可选）与 `driverVersion < fixed_version`（带上限版本号，升级驱动后自动解除）；
   - 初始保守覆盖已知无法稳定运行动态渲染/现代交换链的旧架构：
     - Imagination PowerVR Rogue GE8xxx 系列（`vendorID == 0x1010`，已知早期 Vulkan 驱动在动态渲染/管线编译频繁崩溃）；
     - ARM Mali-T7xx / Mali-T8xx Midgard 系列（`vendorID == 0x13B5`，仅支持早期不完整 Vulkan 1.0/1.1 驱动）；
     - Qualcomm Adreno 5xx 系列（`vendorID == 0x5143`，早期未更新驱动在 `VK_KHR_dynamic_rendering` / 同步屏障存在已知误编译）；
   - 后续在 `T7-COMPAT-01` 真机矩阵实测中发现的新故障驱动，以独立提交追加具体 `vendorID + deviceName + driverVersion` 证据条目（附实测设备与失败症状）。
4. **可观测性**：凡因 API 门槛、缺扩展或黑名单回退至 GLES 3.0，均必须通过 `LNV_LOG_WARNF(ctx, "gpu", ...)` 输出具体设备名、驱动版本与回退原因，严禁静默切换；`lnv_gpu_device_caps` 如实报告 `backend = LNV_GPU_BACKEND_GLES3`。

---

## 4. 决策 3：`tools/shaderc` 离线 GLSL 生成、合并采样器映射与二态 Y 翻转

### 4.1 离线工具链产物与双版本格式（零新增构建期依赖）

复用已锁定的 `DXC v1.9.2609` 与 `SPIRV-Cross (vulkan-sdk-1.4.363.0)`（无需任何新构建依赖）：

```
HLSL ──(DXC)──► SPIR-V ──(SPIRV-Cross --es --version 300)──────► GLSL ES 300  (LNV_GPU_SHADER_GLSL_ES3)
                       └─(SPIRV-Cross --no-es --version 330)───► GLSL 330 core (LNV_GPU_SHADER_GLSL_330)
```

- **为何拆分两种产物格式而非运行时改写文本**（见 §7 **OQ-2**）：
  - 严格的桌面 OpenGL 3.3 Core 驱动（如 Mesa 3.3 / Windows WGL 3.3）不接受 `#version 300 es`（须 4.3+ `GL_ARB_ES3_compatibility`），而 GLES 3.0 驱动不接受 `#version 330 core` 且强制片元着色器 `precision` 限定符；
  - 离线生成两份纯净源码并经 `glslangValidator`（若 CI 可用）做语法校验，零运行时字符串改写风险；
  - **按目标平台裁剪二进制体积**（复用 `#213` 策略）：Android 只编入 `GLSL_ES3`；桌面启用 `LNV_GPU_GLES3=ON` 时默认编入 `GLSL_330`（EGL/ANGLE 配置同时编入 `GLSL_ES3`）；`LNV_GPU_GLES3=OFF` 时两者均不编入。
  - `LnvGpuCaps::shader_format` 按实际创建上下文类型如实返回 `LNV_GPU_SHADER_GLSL_ES3` 或 `LNV_GPU_SHADER_GLSL_330`。

### 4.2 合并图像采样器命名映射（零 `LnvGpuShaderDesc` ABI 变更）

GLSL ES 300 / GLSL 330 core 不支持分离的 `texture2D` 与 `sampler`，`tools/shaderc` 调用 SPIRV-Cross `build_combined_image_samplers()` 并按以下确定性命名约定重命名资源（**无需修改 `LnvGpuShaderDesc` 结构体布局**）：

| 资源类型 | 确定性 GLSL 名称 | 后端反射与绑定规则（`pipeline_create`） |
|---|---|---|
| Uniform 缓冲（`b<slot>`） | UBO 块名 **`lnv_b<slot>`**（顶点阶段 `lnv_vb<slot>`、片元阶段 `lnv_fb<slot>`，以支持 VS 与 FS 复用同一 `b0` 槽号指向不同绑定！） | `glGetUniformBlockIndex` 定位块索引，链接后调用 `glUniformBlockBinding` 分配递增的连续 GL UBO 绑定点 `0..K-1`，记录 `(stage, slot) → gl_ubo_unit` |
| 合并采样器（`t<tex>` × `s<smp>`） | Uniform 变量名 **`lnv_s_v_t<tex>_s<smp>`**（VS）或 **`lnv_s_f_t<tex>_s<smp>`**（FS） | `glGetActiveUniform` 扫描前缀 `lnv_s_` 解析 `(stage, tex_slot, smp_slot)`，为每个活跃组合分配唯一纹理单元 `0..U-1` 并用 `glUniform1i` 固化；绘制前按表调用 `glActiveTexture(GL_TEXTURE0 + unit)` + `glBindTexture` + `glBindSampler(unit, gl_sampler)` |
| 顶点属性输入 | 显式 `layout(location = N)` | 直接对应 `LnvGpuVertexAttribute::location`（0..15） |
| 后端私有 NDC 修正 | **`uniform vec4 u_lnv_ndc_fix;`**（仅 VS；`shaderc` 尾部注入） | `glGetUniformLocation(prog, "u_lnv_ndc_fix")`，仅在 pass 切换或目标类型变化时 `glUniform4fv` |

*(注：因按 `v`/`f` 区分阶段前缀，VS `b0` 与 FS `b0` 绑定不同 UBO 时绝不冲突——与 `ADR-0019` §4.3 D3D12 按阶段拆分规则一致。`render2d.hlsl` 实核 12 对、`render2d_yuv.hlsl` 7 对、`render2d_custom.hlsli` 3 对合并采样器，全部 ≤ GLES 3.0 最低 16 纹理单元上限；且 `ClipTable` 已由 `RFC-0022` §2.5 收敛至 ≤ 16 KiB。)*

### 4.3 默认帧缓冲 / 离屏 FBO 二态 Y 翻转与深度 `[0, 1]` 统一修补

`tools/shaderc` 在生成的每个 GLSL 顶点着色器 `main()` 末尾固定注入两行（零修改 HLSL 源码）：

```glsl
gl_Position.y *= u_lnv_ndc_fix.x;
gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z;
```

后端在 `BEGIN_PASS` 时按目标类型（默认帧缓冲 `fbo == 0` / 宿主 Y-up FBO vs 离屏纹理 FBO `fbo != 0`）与 `clip_control` 支持情况设置统一参数：

| 渲染目标 | 是否具备 `clip_control` | `u_lnv_ndc_fix` `(y_flip, z_scale, z_bias, pass_h)` | `glViewport` / `glScissor` Y | `glFrontFace` | 离屏回读行序 |
|---|---|---|---|---|---|
| **默认帧缓冲（Swapchain，`fbo == 0`）** | 有（`glClipControl(..., GL_ZERO_TO_ONE)`） | `(+1.0, 1.0,  0.0, pass_h)` | `y_gl = pass_h - (y + h)` | 不反转（`CCW→GL_CCW`, `CW→GL_CW`） | 不可回读（无 `COPY_SRC`） |
| **默认帧缓冲（Swapchain，`fbo == 0`）** | 无 | `(+1.0, 2.0, -1.0, pass_h)` | `y_gl = pass_h - (y + h)` | 不反转 | 不可回读 |
| **离屏纹理 FBO（`fbo != 0`）** | 有 | `(-1.0, 1.0,  0.0, pass_h)` | `y_gl = y`（不翻转） | **反转**（`CCW→GL_CW`, `CW→GL_CCW`） | 第 0 行即顶行，`glReadPixels` 零 CPU 翻转 |
| **离屏纹理 FBO（`fbo != 0`）** | 无 | `(-1.0, 2.0, -1.0, pass_h)` | `y_gl = y`（不翻转） | **反转** | 第 0 行即顶行，零 CPU 翻转 |

- **效果**：同一份离线 GLSL 产物同时兼容有/无 `GL_EXT_clip_control`（或 `GL_ARB_clip_control`）驱动，以及默认帧缓冲与离屏 FBO，且离屏渲染纹理与 `glTexSubImage2D` 顶行优先内存完全一致，采样 UV 与回读均无需额外翻转。
- **片元 `SV_Position.y`**：若着色器读取像素行号（`gl_FragCoord.y`），片元阶段可由 SPIRV-Cross 或统一约定 `u_lnv_ndc_fix`（`fbo == 0` 时 `pass_h - gl_FragCoord.y`，`fbo != 0` 时直接 `gl_FragCoord.y`）保证与 D3D/Vulkan/Metal 逐像素一致。

---

## 5. 决策 4：缺失功能能力位如实上报清单（严禁伪装支持）

GLES 3.0 与桌面 GL 3.3 Core 缺少的现代特性一律通过 `RFC-0022` 定义的能力位与格式特性位**如实报告**，调用方或上层模块据此降级，后端**严禁**对不支持功能返回虚假 `LNV_OK` 或静默丢弃：

| 缺失或可选功能 | GLES 3.0 核心 | 桌面 GL 3.3 Core | `RFC-0022` 上报字段 / 能力位 | 启用所需扩展或更高版本 | 不支持时调用返回码 |
|---|---|---|---|---|---|
| **计算着色器 / `ComputePipeline` / `dispatch`** | 缺失 | 缺失 | `LNV_GPU_FEATURE_COMPUTE = 0` | 1.0 GLES3 后端明确不支持（需 ES 3.1 / GL 4.3，留 1.x 评估） | `LNV_ERR_UNSUPPORTED` |
| **存储缓冲 / 存储纹理（`STORAGE`）** | 缺失 | 缺失 | `LNV_GPU_FEATURE_STORAGE_BUFFERS = 0`、`STORAGE_TEXTURES = 0`、`VERTEX_STORAGE_BUFFERS = 0`；格式 `FORMAT_FEATURE_STORAGE = 0` | 同上（1.0 GLES3 后端恒为 0） | `LNV_ERR_UNSUPPORTED` |
| **间接绘制（`INDIRECT`）** | 缺失 | 缺失 | `LNV_GPU_FEATURE_INDIRECT_DRAW = 0` | 1.0 GLES3 后端恒为 0（需 ES 3.1 / GL 4.0） | `LNV_ERR_UNSUPPORTED` |
| **原生深度范围 `[0, 1]`（高精度反向 Z）** | 缺失（默认 `[-1, 1]`） | 缺失（默认 `[-1, 1]`） | `LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE` | ES：`GL_EXT_clip_control`；桌面：`GL_ARB_clip_control` 或 GL 4.5 | 置 0；`Render3D` 自动从反向 Z 退回常规 Z（着色器经 `u_lnv_ndc_fix` 映射至 `[-1, 1]`） |
| **`BGRA8_UNORM` / `BGRA8_UNORM_SRGB`** | 缺失 | `BGRA8` 可用（内部仍推荐 `RGBA8`） | `lnv_gpu_device_format_features(dev, fmt)` | `BGRA8_UNORM`：ES 需 `GL_EXT_texture_format_BGRA8888`；`BGRA8_UNORM_SRGB` 在 ES 无标准扩展，恒返 `0` | `texture_create`/`swapchain_create` 返回 `LNV_ERR_UNSUPPORTED`；`format = 0` 默认选 `RGBA8_UNORM` |
| **`R16_UNORM` / `RG16_UNORM`（10-bit 视频平面）** | 缺失 | 核心支持（`GL_R16`/`GL_RG16`） | `lnv_gpu_device_format_features(dev, fmt)` | ES 需 `GL_EXT_texture_norm16` | 缺位时返回 `LNV_ERR_UNSUPPORTED`；`LnvMediaPlayer` 自动回退至 CPU 8-bit 上传 |
| **浮点渲染目标与混合（`16F` / `32F`）** | `16F`/`32F` 仅采样不可渲染；`32F` 不可线性过滤 | 核心支持 `16F`/`32F` 渲染、过滤与混合 | `FORMAT_FEATURE_RENDER_TARGET` / `BLENDABLE` / `FILTERABLE` | ES：`GL_EXT_color_buffer_float` / `half_float`、`GL_EXT_float_blend`、`GL_OES_texture_float_linear`（或 ES 3.2） | 缺位时 `texture_create(RENDER_TARGET)` / `pipeline_create` 返回 `LNV_ERR_UNSUPPORTED`；`Render3D` HDR 可按需退回 `RGBA8_UNORM_SRGB` |
| **多颜色目标独立混合 / 写掩码（B-04）** | 缺失 | 缺失（GL 4.0 核心） | `LNV_GPU_FEATURE_INDEPENDENT_BLEND` | ES：`GL_EXT_draw_buffers_indexed` 或 ES 3.2；桌面：`GL_ARB_draw_buffers_blend` 或 GL 4.0 | 公共层在 MRT 配置不一致时返回 `LNV_ERR_UNSUPPORTED` |
| **`draw_indexed` 非零 `base_vertex`（B-06）** | 缺失 | **核心支持**（`glDrawElementsInstancedBaseVertex`） | `LNV_GPU_FEATURE_DRAW_BASE_VERTEX` | ES：`GL_EXT/OES_draw_elements_base_vertex` 或 ES 3.2；桌面 GL 3.3 恒置 1 | 公共层在 `base_vertex != 0` 时置命令缓冲错误为 `LNV_ERR_UNSUPPORTED` |
| **各向异性过滤（B-09）** | 缺失 | 缺失（GL 4.6 核心） | `LNV_GPU_FEATURE_ANISOTROPY` 与 `caps.max_anisotropy` | `GL_EXT_texture_filter_anisotropic` 或 GL 4.6 | 无扩展时 `max_anisotropy = 1`；调用方传 `> 1` 按 B-09 静默钳位至 `1` |
| **GPU 时间戳查询** | 缺失 | 核心支持（`GL_ARB_timer_query` / GL 3.3） | `caps.timestamp_queries` | ES：`GL_EXT_disjoint_timer_query`；桌面：GL 3.3 + `GL_QUERY_COUNTER_BITS >= 32` | `false` 时 `lnv_gpu_set_timing(true)` 返回 `LNV_ERR_UNSUPPORTED`。2026-12-31：`timestamp_queries` 一直是 `false`；有计时查询时报告 `LNV_GPU_FEAT_FRAME_TIMING`，只量整帧（RFC-0005） |
| **立方体贴图数组（`CUBE_ARRAY`）** | 缺失 | 缺失（GL 4.0 核心） | `LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY` | ES：`GL_EXT_texture_cube_map_array` 或 ES 3.2；桌面：`GL_ARB_texture_cube_map_array` 或 GL 4.0 | `texture_create(CUBE_ARRAY)` 返回 `LNV_ERR_UNSUPPORTED` |
| **硬件上限差异（B-05）** | UBO 最低 16 KiB、12/阶段；纹理 16/阶段 | UBO 最低 16 KiB、12/阶段；纹理 16/阶段 | `caps.max_uniform_block_size`、`max_uniform_buffers_per_stage`、`max_sampled_textures_per_stage`、`max_texture_2d`、`max_msaa_samples` | 按 `glGetIntegerv` 实际查询并向下夹至 `gpu.h` API 上限 | 超限时 `shader_create`/`pipeline_create`/`push_uniforms` 返回 `LNV_ERR_LIMIT_EXCEEDED` |

*(注：`first_instance != 0` 在无 `GL_EXT_base_instance` 时由后端通过 `LNV_GPU_STEP_INSTANCE` 属性基址偏移完整模拟，支持 Render2D 全部合批路径；`2D_ARRAY` 渲染目标经核心 `glFramebufferTextureLayer` 支持，`MSAA_RESOLVE` 经核心 `glBlitFramebuffer` 支持并严禁对整数格式置位。)*

---

## 6. 决策 5：`include/lunivect/gpu_gles3.h` 嵌入宿主 GL 状态保存 / 恢复契约（R-13）

与 `gpu_d3d11.h` / `gpu_vulkan.h` / `gpu_metal.h` / `ADR-0019` §6 对齐，满足 R-13 宿主零污染要求：

### 6.1 设备导入与恢复

```c
typedef uint32_t LnvGpuGles3ImportFlags;
/* Host resets its own GL state after Lunivect submits; skip glGet* save/restore around execute. */
#define LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY 0x1u

typedef void *(*LnvGpuGles3GetProcAddress)(const char *name, void *user);

typedef struct LnvGpuGles3Import {
    uint32_t size;                             /* = sizeof(LnvGpuGles3Import) */
    LnvGpuGles3GetProcAddress get_proc_address;/* required: resolves GL / GLES3 symbols */
    void *get_proc_user;                       /* passed through to get_proc_address */
    LnvGpuGles3ImportFlags flags;              /* 0 = save & restore host GL state */
} LnvGpuGles3Import;
```

- 拟议入口：`lnv_gpu_device_import_gles3`、`lnv_gpu_device_restore_gles3`（上下文丢失后用新宿主上下文重建对象）、`lnv_gpu_texture_import_gles3`（导入宿主 `GLuint texture`，`LnvGpuGles3TextureImport`），以及用于 Qt `QOpenGLWidget` / Android `GLSurfaceView` 非零默认 FBO 的 `lnv_gpu_texture_import_gles3_fbo`（见 §7 **OQ-4**）；
- **属主线程与 Current Context 契约**：
  1. 宿主负责在每次调用任意 `lnv_gpu_*` / `lnv_render2d_*` 函数前，确保已导入的 GL/GLES3 上下文在 `LnvContext` 属主线程上处于 current 状态；
  2. Lunivect 在嵌入模式下**绝不**调用 `eglMakeCurrent` / `wglMakeCurrent` / `glXMakeCurrent`，也**绝不**销毁宿主上下文或宿主传入的 `GLuint` 纹理/FBO；
  3. 帧完成度支持两种模式：若宿主在导入时不显式上报完成度，后端仍可使用同一上下文上的 `glFenceSync` 追踪完成度；宿主亦可通过 `lnv_gpu_frame_completed` 统一协同。

### 6.2 默认宿主 GL 状态保存 / 恢复集合（未设 `LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY` 时）

在 `execute`、资源创建/上传/回读与销毁的入口前保存、出口前严格恢复以下全部可能被 Lunivect 改动的 GL 状态（并重置 Lunivect 内部状态镜像，因宿主在两次调用之间可能已修改 GL 状态）：

1. **绑定对象**：`GL_VERTEX_ARRAY_BINDING`（VAO）、`GL_CURRENT_PROGRAM`、`GL_DRAW_FRAMEBUFFER_BINDING`、`GL_READ_FRAMEBUFFER_BINDING`、`GL_ARRAY_BUFFER_BINDING`、`GL_ELEMENT_ARRAY_BUFFER_BINDING`、`GL_PIXEL_PACK_BUFFER_BINDING`、`GL_PIXEL_UNPACK_BUFFER_BINDING`、`GL_COPY_READ_BUFFER_BINDING`、`GL_COPY_WRITE_BUFFER_BINDING`；
2. **光栅与混合状态**：`GL_VIEWPORT`、`GL_SCISSOR_TEST` 与 `GL_SCISSOR_BOX`、`GL_BLEND`、`GL_BLEND_SRC_RGB`/`DST_RGB`/`SRC_ALPHA`/`DST_ALPHA`、`GL_BLEND_EQUATION_RGB`/`ALPHA`、`GL_BLEND_COLOR`、`GL_COLOR_WRITEMASK`（启用独立混合时逐 draw buffer 保存/恢复）、`GL_CULL_FACE`、`GL_CULL_FACE_MODE`、`GL_FRONT_FACE`、`GL_DEPTH_TEST`、`GL_DEPTH_FUNC`、`GL_DEPTH_WRITEMASK`、`GL_STENCIL_TEST` 及前后两面 stencil func/op/mask；桌面 GL 另保存 `GL_FRAMEBUFFER_SRGB`；若启用了 `clip_control` 则保存并恢复 `GL_CLIP_ORIGIN` / `GL_CLIP_DEPTH_MODE`；
3. **纹理、采样器与 UBO 槽位**：保存 `GL_ACTIVE_TEXTURE` 以及**本次调用实际碰触到的纹理单元**上的 `GL_TEXTURE_BINDING_2D`/`2D_ARRAY`/`CUBE_MAP`（若支持另含 `CUBE_MAP_ARRAY`）与 `GL_SAMPLER_BINDING`，以及**本次碰触到的 `GL_UNIFORM_BUFFER` 索引绑定**（buffer、start、size）与普通 `GL_UNIFORM_BUFFER_BINDING`；
4. **像素传输参数**：`GL_PACK_ALIGNMENT`/`PACK_ROW_LENGTH`/`PACK_SKIP_ROWS`/`PACK_SKIP_PIXELS`、`GL_UNPACK_ALIGNMENT`/`UNPACK_ROW_LENGTH`/`UNPACK_SKIP_ROWS`/`UNPACK_SKIP_PIXELS`；
5. **Android 视频零拷贝（`@stability experimental`）**：未来在 Android GLES 3.0 路径通过 `EGL_ANDROID_get_native_client_buffer` + `EGL_KHR_image_base` + `GL_OES_EGL_image_external_essl3` 导入 `AHardwareBuffer` 为外部单纹理（`GL_TEXTURE_EXTERNAL_OES`），独立于 `stable` `gpu_gles3.h` 嵌入契约。

---

## 7. 架构决策定案（已定案，Claude，2026-12-15，PR #264）

1. **OQ-1（已定案，Claude，2026-12-15：采用方案 A）**：
   - 在 `include/lunivect/gpu.h` 中新增 **`LNV_GPU_BACKEND_GLES3 = 5u`**，与 `LNV_GPU_GLES3` CMake 开关、`include/lunivect/gpu_gles3.h` 及任务书保持完全一致，文档注释写明涵盖 OpenGL ES 3.0+ 与桌面 OpenGL 3.3 Core（纯增量追加枚举值，不破坏现有 ABI）。
   - *(已否决方案 B：`LNV_GPU_BACKEND_OPENGL = 5u`。)*
2. **OQ-2（已定案，Claude，2026-12-15：采用方案 A）**：
   - 在 `LnvGpuShaderFormat` 新增两项 **`LNV_GPU_SHADER_GLSL_ES3 = 6u`** 与 **`LNV_GPU_SHADER_GLSL_330 = 7u`**，由 `tools/shaderc` 经 SPIRV-Cross 离线分别生成并按平台开关裁剪体积；`LnvGpuCaps::shader_format` 按实际上下文返回对应格式，零运行时文本改写。
   - *(已否决方案 B：运行时改写着色器文本。)*
3. **OQ-3（已定案，Claude，2026-12-15：采用方案 A）**：
   - Android `API < 29` 在 `AUTO` 模式下直接选择 GLES 3.0，`API >= 29` 优先 Vulkan 并辅以保守驱动黑名单（显式请求 `LNV_GPU_BACKEND_VULKAN` 可绕过黑名单）。
   - *(已否决方案 B：`API >= 28` 即在 `AUTO` 尝试 Vulkan。)*
4. **OQ-4（已定案，Claude，2026-12-15：采用方案 A）**：
   - 在 `include/lunivect/gpu_gles3.h` 提供 **`lnv_gpu_texture_import_gles3_fbo(device, &LnvGpuGles3FboImport, &out_texture)`**（含 `GLuint fbo`、`width`、`height`、`format`、`bool y_up`），将宿主 FBO 包装为只写 `RENDER_TARGET` 的 `LnvGpuTexture` 句柄，直接传入 `LnvGpuRenderPassDesc`，与其他后端纹理导入一致并支持同进程多 `QOpenGLWidget`。
   - *(已否决方案 B：设备级单一 `default_fbo`。)*

---

## 8. 后果与风险

- **正面**：零新增运行时第三方库依赖、零新增构建期工具依赖；95% 代码在 GLES 3.0 与桌面 GL 3.3 Core 间共享，使桌面 Linux/Windows CI 即可持续回归绝大部分 GLES 3.0 后端逻辑；严格的能力位上报与 `ClipTable` ≤ 16 KiB 收敛保证了低端 Android 真机与老旧桌面核显的行为可预测。
- **风险与缓解**：
  - 移动 GLES 驱动在 `glReadPixels` 非 `RGBA8` 格式、FBO 完整性与 `glFenceSync` 存在历史差异 → 在 `T7-GPU-01` 建立桌面 GL 3.3 Core（Mesa llvmpipe + 硬件）CI Golden，并在 `T7-COMPAT-01` 于低端 Android 真机（M1-Low）实测验证；
  - 嵌入模式下 `glGet*` 状态保存/恢复有一定驱动开销 → 默认完整保存/恢复保安全，为自行管理状态的宿主提供 `LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY` 零查询快路径，并配 `examples/embed-gles3/` 与状态回归测试。
