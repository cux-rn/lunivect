# Rendering 01 · GPU 后端选择与 RHI 设计

> 状态：Phase 0 草案 · 2026-12-01 · 对应决策：ADR-0003（Proposed，PoC-2 后转 Accepted）

## 1. 设计目标与边界

1. 服务对象：Render2D、Render3D、Media 视频纹理、未来 GPU Compute。**不是**通用 AAA 引擎 RHI。
2. 抽象层级：与 SDL_GPU / WebGPU / sokol_gfx / Qt QRhi 同级——显式的管线状态对象、渲染通道、命令缓冲；**资源状态转换由后端自动跟踪**，不暴露 barrier。
3. 核心特性集限制在 WebGPU 能表达的范围内（R-22），其余通过能力查询暴露为扩展。
4. 每个后端支持**导入外部设备、命令缓冲与渲染目标**（Embedded 硬约束）。
5. 先做小，再扩展：Phase 1 只实现 2D 所需的子集（见 §9）。

## 2. 后端评估

| 后端 | 优点 | 缺点 | 结论 |
|---|---|---|---|
| **D3D11** | 驱动成熟稳定；隐式同步，设备丢失处理简单；DXGI Flip 模型 + 等待对象可实现低延迟；与 Media Foundation/D3D11VA 视频解码互操作成熟；**现存原生程序中最常见的嵌入宿主**；Qt Quick 在 Windows 默认使用 D3D11 | 无显式多线程录制；无 bindless；新特性停止演进；着色器只接受 DXBC（需 FXC，仅 Windows） | **Windows 首个后端**（PoC-2 验证延迟与帧时间） |
| **D3D12** | 显式控制、Compute、新特性（Mesh Shader、增强 barrier）；SDL_GPU/Godot 选择 | 复杂度高（描述符堆、资源状态、围栏）；错误更易导致 TDR；对 2D GUI 收益有限 | **待定**：3D/Compute 阶段视需求加入；PoC-2 若显示 D3D11 延迟劣势则提前 |
| **Vulkan** | Windows/Linux/Android 通用；显式；验证层完善 | 样板代码多；Windows 上部分旧核显驱动质量参差；macOS 需 MoltenVK | **第二个后端，Phase 1 同步实现**（Linux 主后端、Android 主后端、Windows 可选） |
| **Metal** | Apple 平台唯一一等公民；API 相对简洁 | 需 Objective-C；需 Apple 硬件测试 | **第三个后端，Phase 2** |
| OpenGL / GLES | 兼容性广 | macOS 已废弃；驱动行为差异大；与显式 API 模型不一致 | **不做**（1.0 前）；有真实嵌入需求时按 RFC 评估 |
| WebGPU | 远期 WASM | 浏览器外生态仍在演进 | 远期；核心特性集预留兼容 |

**为什么不直接用 SDL_GPU**：无法导入宿主设备、没有 D3D11 后端（已核验，见需求审查 R-11）。

## 3. 对象模型

| 对象 | 类型 | 说明 |
|---|---|---|
| `LnvGpuDevice` | 系统对象（指针） | 创建或导入；能力查询；资源工厂 |
| `LnvGpuSwapchain` | 系统对象 | 绑定 `LnvNativeSurface`；格式、色彩空间、呈现模式、在途帧数 |
| `LnvGpuBuffer` | 句柄 | 用途标志：VERTEX / INDEX / UNIFORM / STORAGE / INDIRECT / COPY_SRC / COPY_DST；内存类型：GPU_ONLY / UPLOAD / READBACK |
| `LnvGpuTexture` | 句柄 | 1D/2D/2DArray/3D/Cube；用途：SAMPLED / RENDER_TARGET / DEPTH_STENCIL / STORAGE；mip、MSAA、格式 |
| `LnvGpuSampler` | 句柄 | 过滤、寻址、各向异性、比较 |
| `LnvGpuShader` | 句柄 | 从字节码创建（按后端格式），附带反射信息（绑定布局） |
| `LnvGpuPipeline` | 句柄 | 图形/计算管线：着色器、顶点布局、混合、深度模板、光栅化、目标格式、MSAA |
| `LnvGpuBindGroup` | 帧内临时 | 资源绑定（纹理/采样器/缓冲），按管线布局校验 |
| `LnvGpuCommandBuffer` | 帧内临时 | 录制渲染通道、拷贝、计算；单线程录制（Phase 1） |
| `LnvGpuFence` / 帧令牌 | 值 | CPU 侧等待 GPU 完成 |

### 3.1 API 草案（节选）

```c
typedef struct LnvGpuDeviceDesc {
    uint32_t size;
    LnvGpuBackend backend;           /* LNV_GPU_BACKEND_AUTO / D3D11 / VULKAN / METAL / D3D12 */
    uint32_t flags;                  /* LNV_GPU_DEBUG | LNV_GPU_PREFER_LOW_POWER | LNV_GPU_REQUIRE_HARDWARE */
    uint32_t frames_in_flight;       /* 1..3，默认 2 */
} LnvGpuDeviceDesc;

LNV_API LnvResult lnv_gpu_device_create(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out);
LNV_API void      lnv_gpu_device_caps(const LnvGpuDevice *dev, LnvGpuCaps *out_caps);

LNV_API LnvResult lnv_gpu_begin_frame(LnvGpuDevice *dev, LnvGpuFrame *out_frame);   /* 分配本帧环形资源 */
LNV_API LnvResult lnv_gpu_acquire_command_buffer(LnvGpuDevice *dev, LnvGpuCommandBuffer **out_cmd);
LNV_API LnvResult lnv_gpu_cmd_begin_render_pass(LnvGpuCommandBuffer *cmd, const LnvGpuRenderPassDesc *rp);
LNV_API void      lnv_gpu_cmd_set_pipeline(LnvGpuCommandBuffer *cmd, LnvGpuPipeline pipe);
LNV_API void      lnv_gpu_cmd_set_bind_group(LnvGpuCommandBuffer *cmd, uint32_t slot, const LnvGpuBindGroupDesc *bg);
LNV_API void      lnv_gpu_cmd_push_uniforms(LnvGpuCommandBuffer *cmd, uint32_t slot, const void *data, uint32_t bytes); /* 帧环形常量缓冲 */
LNV_API void      lnv_gpu_cmd_draw_indexed(LnvGpuCommandBuffer *cmd, uint32_t index_count, uint32_t instance_count,
                                           uint32_t first_index, int32_t base_vertex, uint32_t first_instance);
LNV_API void      lnv_gpu_cmd_end_render_pass(LnvGpuCommandBuffer *cmd);
LNV_API LnvResult lnv_gpu_submit(LnvGpuDevice *dev, LnvGpuCommandBuffer *cmd);
LNV_API LnvResult lnv_gpu_present(LnvGpuSwapchain *sc, const LnvGpuPresentDesc *p);
LNV_API LnvResult lnv_gpu_end_frame(LnvGpuDevice *dev);
```

### 3.2 资源状态跟踪

- 用户只声明用途；后端在渲染通道开始/结束、拷贝前后、作为采样源前插入必要转换（D3D11 为空操作；Vulkan/D3D12 记录每个子资源的当前状态，渲染通道边界批量合并转换）。
- 为简化跟踪：一个纹理在同一渲染通道内不能既是目标又被采样（与 WebGPU 一致，运行时校验）。

### 3.3 绑定模型

- 每个管线最多 4 个绑定组（slot 0–3）；约定：0 = 每帧/视图常量，1 = 材质/批次，2 = 对象，3 = 保留。
- 后端映射：D3D11 → 槽位表；Vulkan → 每帧描述符池（帧末整体重置）；Metal → argument 索引；D3D12 → 描述符环形堆。

## 4. 着色器跨平台编译

| 项 | 方案 |
|---|---|
| 源语言 | HLSL（SM 5.0 子集，以兼容 D3D11/FXC）——或 Slang（PoC-2 比较：Slang 能否稳定输出 D3D11 可用字节码、MSL 质量） |
| D3D11 | FXC → DXBC（仅 Windows 构建机） |
| Vulkan | DXC `-spirv` → SPIR-V |
| Metal | SPIR-V → SPIRV-Cross → MSL →（可选）离线 metallib |
| D3D12 | DXC → DXIL |
| 反射 | 工具从 SPIR-V 提取绑定布局，生成 C 结构；运行时创建管线时与布局比对 |
| 内置着色器 | 构建时生成并**入库**（见构建文档 §1.3） |
| 用户自定义着色器 | `lunivect shaderc` 生成同格式的多后端包（`.lnvshader`：头 + 各后端字节码 + 反射）；运行时**不**编译 HLSL |

### 4.1 实现：`tools/shaderc`（T1-GPU-04，2026-12-02）：输入与 DXBC

**每个着色器配一个 `<name>.shader.json`**，写明三项：HLSL 源文件、入口与阶段、"资源名 → 绑定组/绑定号"。
- 寄存器号（D3D11 的 b/t/s，即 `slot`）写在 HLSL 的 `register(...)` 里，由编译器的反射确认。
- 组/绑定号是 Vulkan 需要的信息。SM5.0 的 HLSL 没有 `space`，所以放在旁边的 JSON 里，不靠解析源码注释。

**工具的处理步骤**：
1. 用 fxc 编译两遍：一遍带反射，用来读；一遍去掉反射和调试信息，用来嵌入。
2. 直接解析 DXBC 的 RDEF（资源绑定、常量缓冲大小）和 ISGN（顶点输入）段。
3. 检查规则：
   - 用到的资源必须在 JSON 里登记；
   - 不支持资源数组和 UAV；
   - 寄存器不能超出 D3D11 上限；
   - 顶点输入只能是 `TEXCOORD<n>` 或系统值。
4. 生成头文件 `<name>.h`，内容是字节数组、`LnvGpuBindingDecl` 数组（`min_size` 取常量缓冲实际大小），以及 `lnv_shader_<name>_<entry>(format, &desc)` 访问函数。

**输出是确定性的**：同一源码在不同目录生成的结果逐字节相同。生成物提交到仓库，并登记在 `tools/checks/generated.json` 的 `platforms: ["win32"]` 项下，由 Windows CI 重新生成比对；源码改了而生成物没更新，CI 就会失败（本机已用故意改动验证）。

### 4.2 SPIR-V 与 MSL（2026-12-02）

**编译器版本锁定**：版本写在 `tools/shaderc/toolchain.json`，`shaderc.py` 拒绝使用其他版本，保证每台机器生成的字节相同。
- DXC 1.9.2609：发布包，使用前核对 sha256。
- SPIRV-Cross `vulkan-sdk-1.4.363.0`：没有二进制发布，克隆该标签、核对提交号后从源码编译。
- 安装：`python tools/shaderc/fetch_toolchain.py --dest <目录>`，它会打印 `LNV_DXC`、`LNV_SPIRV_CROSS` 两个变量。Windows CI 用同一脚本安装并缓存。

**SPIR-V**（SPIR-V 1.3，Vulkan 1.1）：
1. DXC 编译时用 `-HV 2018`，让语义与 fxc 一致。HLSL 2021 会改变 `&&`/`||`、`?:` 的求值方式，同一份源码在两个后端上行为可能不同。
2. DXC 只能按寄存器分配绑定号；它还要求源码里**每个**声明的资源都有映射，即使入口没有用到。所以不用 `-fvk-bind-register`，改用寄存器偏移：
   - b 号不偏移，t 号偏移 100，s 号偏移 200；
   - shaderc 先从绑定号反推寄存器，与 fxc 的反射核对，不一致就报错；
   - 再把 DescriptorSet/Binding 直接改写成 JSON 里的组/绑定号。改写只替换数值，不增减指令，DXC 自带的 SPIR-V 校验仍然有效。
3. 常量缓冲布局：不使用 `-fvk-use-dx-layout`，因为 D3D 的打包规则允许把成员塞进前一个结构体或数组的尾部空隙，而 Vulkan 需要 scalar block layout 才接受这种排布。改为逐个比较顶层成员偏移：fxc 的 RDEF 一份，SPIR-V 的 Offset 一份，不一致就报错，让作者补显式填充。这样同一个 C 结构体在两个后端都能用。
4. 位置号：
   - DXC 按**声明顺序**编位置号，所以顶点输入必须满足 `TEXCOORD<n>` = location n，即按 TEXCOORD0、1、2… 顺序声明且不跳号；
   - 片元输出 `SV_Target<n>` 必须是 location n；
   - 同一个 spec 里，顶点输出与片元输入的同名语义必须同号（Vulkan 和 Metal 都按位置号匹配，D3D 按语义名匹配）。
5. `-fvk-use-dx-position-w`：片元着色器读 `SV_Position.w` 时与 D3D 一致。y 方向不翻转，Vulkan 后端用负高度视口处理（§6）。

**MSL 2.1**（macOS 10.14 / iOS 12；这是暂定值，Metal 后端开工时再定）：
- 由 SPIRV-Cross 从同一份 SPIR-V 生成。输入是另一份改写过的 SPIR-V（set 0，binding = `slot`），配合 `--msl-decoration-binding`，于是 `[[buffer(n)]]`、`[[texture(n)]]`、`[[sampler(n)]]` 都等于 D3D11 寄存器号，与 `LnvGpuBindingDecl::slot` 一致。
- 顶点输入是 `[[attribute(location)]]`。
- **约定**：Metal 的 buffer 参数表由常量缓冲与顶点缓冲共用。常量缓冲占 0–13（`LNV_GPU_MAX_UNIFORM_SLOTS`），Metal 后端必须把顶点缓冲放在 16 及以上。
- `code` 是 UTF-8 源码，`code_size` 不含其后的 NUL。入口函数名在 MSL 里可能被改（例如 `main` 会变成 `main0`）；访问函数会按格式给出正确的 `entry_point`。

**验证范围**：
- SPIR-V：DXC 自带校验器检查改写前的模块；Linux CI 用 `spirv-val` 检查入库的最终模块；绑定、位置号、布局由 shaderc 自查。
- MSL：macOS CI（`shaders-macos.yml`）用 `xcrun metal -std=macos-metal2.1` 编译入库的源码。为控制计费，只在着色器相关路径变化时运行。
- 两者都没有在 Vulkan 驱动或 Metal 设备上运行过，后端尚未实现。见 KNOWN_ISSUES KI-019。

## 5. 交换链、色彩与呈现

- 默认格式 `BGRA8_UNORM`（呈现）+ 渲染时使用 sRGB 视图（`_SRGB`）以获得硬件 sRGB 编码；支持 sRGB 视图的平台在 Vulkan 上需 `VK_KHR_swapchain_mutable_format` 或直接创建 sRGB 交换链（按能力选择）。
- **混合在线性空间进行**（渲染目标为 sRGB 格式时硬件自动线性化/编码）。UI 颜色输入为 sRGB 8 位，进入着色器前转线性。注意：线性空间混合会让半透明文字/阴影与"浏览器式 sRGB 空间混合"的观感不同——Render2D 提供 `LNV_BLEND_SPACE_SRGB` 兼容模式（离屏 UNORM 目标）以便设计稿一致（PoC-2 对比后定默认）。
- Alpha：内部一律**预乘 alpha**；图片导入时转换。
- HDR 扩展（Phase 6+）：`RGBA16F` + scRGB（Windows）/ `extendedLinearSRGB`（Apple）/ HDR10 PQ；UI 的 SDR 内容按"参考白"映射。能力查询报告显示器 HDR 能力。
- 呈现模式与帧等待见 `docs/architecture/09-frame-scheduling.md` §3。

## 6. 坐标系差异（后端内部处理，上层统一）

| 项 | 统一约定（上层） | D3D | Vulkan | Metal |
|---|---|---|---|---|
| NDC y | 向上 | 向上 | **向下** → 使用负高度视口（Vulkan 1.1 核心）翻转 | 向上 |
| NDC z | [0,1] | [0,1] | [0,1] | [0,1] |
| 纹理坐标原点 | 左上 | 左上 | 左上 | 左上 |
| 帧缓冲原点 | 左上 | 左上 | 左上 | 左上 |
| 正面 | 逆时针 | 可配置 | 可配置（绕序在帧缓冲坐标中判定；负高度视口下画面朝向与 D3D 相同，所以直接映射、无需补偿，测试 `cull_winding` 验证） | 可配置 |

渲染到纹理再采样的路径在 Golden 测试中覆盖，防止上下颠倒类错误。

## 7. 多窗口、离屏、设备丢失

- **多窗口**：一个设备多个交换链；每帧只为脏窗口获取后备缓冲。
- **离屏**：渲染目标纹理 + 回读（`READBACK` 缓冲，异步映射，帧延迟 ≥ 1）；用于截图、Golden 测试、Inspect、无头 ELF。
- **设备丢失**：D3D11/D3D12 检查 `Present`/`GetDeviceRemovedReason`；Vulkan `VK_ERROR_DEVICE_LOST`；Metal 命令缓冲错误。流程：停止提交 → 通知上层（`LNV_EVENT_GPU_DEVICE_LOST`）→ 销毁全部原生对象 → 重建设备 → 按资源重建描述重建（见内存文档 §4）→ `LNV_EVENT_GPU_DEVICE_RESTORED`。目标：Gallery 在强制 TDR 后 2 秒内恢复，用户状态不丢失。

## 8. 显存管理

- Vulkan：VMA（MIT）；D3D12：D3D12MA（MIT）；D3D11/Metal：驱动管理 + 自有缓冲子分配（小缓冲合并）。
- 预算：`lnv_gpu_memory_stats()` 报告各类别占用（纹理、缓冲、图集、暂存）；Windows 上读取 DXGI `QueryVideoMemoryInfo` 预算并在超预算时通知图集/缓存降级。

## 9. 分阶段特性

| 阶段 | 特性 |
|---|---|
| Phase 1 | 设备创建/导入（D3D11、Vulkan）、交换链、缓冲、2D 纹理、采样器、图形管线、渲染通道、帧环形上传、离屏回读、调试名、设备丢失（D3D11） |
| Phase 2 | Metal；纹理数组；MSAA；时间戳查询；Vulkan 设备丢失 |
| Phase 4 | 外部纹理导入（视频帧，多平面 NV12/P010 采样视图） |
| Phase 6 | 深度模板、立方体贴图、实例化、计算管线、存储缓冲/纹理、间接绘制；D3D12 后端（若决定） |
| Phase 6+ | HDR 交换链、多队列（异步计算），按需 |

## 10. 能力查询（节选）

```c
typedef struct LnvGpuCaps {
    LnvGpuBackend backend; uint32_t vendor_id, device_id; char device_name[128]; char driver_version[64];
    uint32_t max_texture_2d, max_texture_array_layers, max_msaa_samples;
    bool compute, storage_textures, timestamp_queries, bc_compression, astc_compression, hdr_output;
    bool external_texture_nv12, tearing_supported, present_wait;
    uint64_t dedicated_video_memory, shared_system_memory;
} LnvGpuCaps;
```

## 10.1 公共层实现（T1-GPU-01，2026-12-02）

实现位于 `include/lunivect/gpu.h`（公共 API）、`include/lunivect/backend/gpu.h`（后端 SPI）、`src/gpu/common/`。

**录制即校验，后端只执行。**
- 每个 `lnv_gpu_cmd_*` 调用在录制时对照当前状态校验，并把句柄解析成后端对象，写入一条定长命令（`LnvGpuCmd`）。后端拿到的是已校验、已解析的命令流，不接触句柄表。
- 选这种方式有三个原因：
  - 校验只写一份，不用在 D3D11、Vulkan、Metal 里各写一遍；
  - Vulkan 的屏障合并需要整个渲染通道的信息；
  - 将来启用渲染线程时，命令流就是"帧包"（08-threading §2）。
- 代价：每条命令多一次复制，2D 场景下量很小。

**错误模型。** 与 WebGPU 的编码器一致：
- 录制函数返回 `void`，第一个错误让命令缓冲进入错误状态，后续调用被忽略；
- `lnv_gpu_submit` 返回该错误、丢弃整个命令缓冲，详细信息在 `lnv_context_last_error`；
- 有错误的命令缓冲不会到达后端（测试中逐条验证）。

**帧与完成跟踪。**
- 帧号从 1 开始。`begin_frame` 等待 `frame − frames_in_flight` 完成。
- 完成进度有两个来源：
  - 后端的 `completed_frame/wait_frame`（fence）；
  - Embedded 模式下宿主调用 `lnv_gpu_frame_completed`。这种模式下无法等待，帧未完成时 `begin_frame` 返回 `LNV_ERR_BUSY`。

**延迟销毁（07-memory §4）。**
- `destroy` 立刻使句柄失效。原生对象登记到"可能使用它的最后一帧"：帧内为当前帧，帧间为最后结束的帧。
- 该帧完成后才释放。从未提交使用过的对象立即释放。

**帧环形上传。**
- 每个在途帧槽有自己的上传块，可作为顶点、索引、uniform 或拷贝源绑定。
- 槽在其上一帧完成后才复用。某帧用了多块时，下次复用前合并成一块足够大的，稳态下每槽一块、无堆分配（有测试）。
- `buffer_update/texture_update` 的数据立即复制进上传内存，在下一次 `submit` 的命令之前执行。纹理上传按 256 字节行距、512 字节偏移排布，以满足 D3D12/Vulkan 的拷贝对齐。

**交换链。**
- 后备缓冲以每个交换链一个内部纹理句柄表示：`acquire` 时绑定原生对象，`present` 时清空。
- 在这之外把它用作渲染目标会被校验拒绝，而不是画进过期的缓冲。

**设备丢失。**
- 后端返回 `LNV_ERR_DEVICE_LOST` 后设备进入丢失状态：之后的操作都返回该错误，`end_frame` 仍会关闭帧，`destroy` 仍能工作。
- 恢复（RFC-0001，T1-GPU-02，`src/gpu/common/recovery.c`）：
  - 公共层为每个对象保存创建描述。着色器字节码由着色器和用它建的管线共同持有（计数），所以“建完管线就销毁着色器”的用法也能重建管线。
  - 恢复时先释放全部原生对象、延迟销毁队列和上传内存，再让后端 `device_release` / `device_recreate`，然后按描述逐个重建：缓冲、纹理、采样器、着色器、管线（用临时着色器对象）、交换链，并重新设置调试名。
  - 句柄和交换链指针不变；帧编号继续，丢失前结束的帧都算完成；`lnv_gpu_device_generation` 加一。
  - 缓冲和纹理的内容不恢复，所有者看到 `generation` 变化后重新上传（07-memory §4 的“所有者重建”）。
  - 导入的纹理属于旧设备，恢复前必须销毁，否则返回 `LNV_ERR_PRECONDITION`。
  - 新设备建不起来（驱动还在重置）时设备保持丢失、不泄漏，可以稍后再试。
  - `lnv_gpu_device_simulate_loss` 先等 GPU 空闲再进入丢失状态，供应用测试自己的恢复代码。
  - 后端：D3D11 已实现；Vulkan 是 Phase 2（返回 `LNV_ERR_NOT_IMPLEMENTED`）。

**测试。**
- `tests/gpu/test_backend.c` 是只供测试的 CPU 后端：清屏和拷贝在测试声明某帧"GPU 完成"时才执行。
- 这样以下两类错误会被直接检测到：
  - 过早释放：GPU 仍在使用时被销毁；
  - 上传内存过早复用：数据会被覆盖。
- 它不做光栅化。Golden 测试需要真实后端（T1-GPU-05）。

**与 §3.1 草案的差异。**
- `lnv_gpu_cmd_push_uniforms` 增加 `binding` 参数，直接写入绑定组的某个槽。
- `lnv_gpu_begin_frame` 返回帧号与已完成帧号。
- 交换链的 `present` 不带描述结构（Phase 1 没有参数）。
- 内置后端尚不存在，`lnv_gpu_device_create` 对其返回 `LNV_ERR_NOT_IMPLEMENTED`（对本平台没有的后端返回 `LNV_ERR_UNSUPPORTED`）。

## 10.2 D3D11 后端（T1-GPU-02，2026-12-02）

实现位于 `src/gpu/d3d11/d3d11.c`，嵌入接口在 `include/lunivect/gpu_d3d11.h`。

**设备。**
- 要求特性级别 11_0 和 D3D11.1 运行时，并要求常量缓冲偏移与部分更新（`D3D11_OPTIONS`）。
- 硬件设备创建失败且没有设置 `REQUIRE_HARDWARE` 时，回退到 WARP 并记录警告。`SOFTWARE` 标志直接使用 WARP。
- 请求了调试层但系统没有安装时，记录警告后不带调试层继续创建。

**绑定。**
- D3D11 没有绑定组，每个阶段各有一组扁平寄存器。因此 `LnvGpuBindingDecl` 增加了 `slot`：
  - D3D11 上就是 b#/t#/s# 寄存器号；
  - Metal 上是参数索引；
  - Vulkan 不用它，用 group/binding。
- 公共层检查同一着色器内同类 `slot` 不重复、不超出 D3D11 的寄存器数量。
- 顶点属性按语义匹配：location L ↔ `TEXCOORD<L>`。

**常量缓冲。**
- uniform 以 `*SetConstantBuffers1` 的偏移绑定，单位是 16 个常量（256 字节）。所以 uniform 偏移对齐是 256，缓冲尺寸也向上取整到 256。
- D3D11 不允许同一缓冲同时作为常量缓冲和顶点/索引缓冲。这条限制提升到公共层，对所有后端生效。
- 只更新常量缓冲的一部分时，D3D11 要求 `NO_OVERWRITE` 或 `DISCARD`。前者在 GPU 仍读该区域时不安全，后者会丢掉其余内容。所以改为先写入上传内存的顶点缓冲副本，再在 GPU 上按顺序 `CopySubresourceRegion`。这个问题是调试层发现的。

**上传与回读。**
- 上传内存是 CPU 内存。拷贝直接 `UpdateSubresource`；绑定为顶点或 uniform 时，再按需同步到对应的 GPU 副本（TD-008）。
- D3D11 不能把纹理拷进缓冲，所以纹理到缓冲的拷贝只用于 READBACK（公共层规则）。实现上先拷进暂存资源，读取时再取回。

**帧完成。** 每帧一个 event query。等待时先让出 CPU，再 `Sleep(1)`（TD-009）。

**交换链。**
- 使用 flip-discard 加帧延迟等待对象，`SetMaximumFrameLatency(1)`。
- `_SRGB` 格式通过 sRGB 渲染目标视图实现（flip 模型的缓冲本身不能是 sRGB）。
- 呈现模式：`FIFO` = `Present(1)`，`MAILBOX` = `Present(0)`，`IMMEDIATE` = `Present(0, ALLOW_TEARING)`，后者只在支持时提供。

**嵌入。**
- `lnv_gpu_device_import_d3d11` 包装宿主的设备和即时上下文。
- 每次 execute 前后保存并恢复 Lunivect 会改动的全部管线状态（05-context §4.1）。GS/HS/DS 在 Lunivect 绘制期间置空，结束后恢复。
- 测试 `gpu.d3d11.embed_state` 逐项比较宿主状态，并确认设备引用计数复原。
- `lnv_gpu_texture_import_d3d11` 包装宿主的 `ID3D11Texture2D`（同一设备、2D、单层单采样、Lunivect 认识的格式），按 `usage` 建自己的视图；`usage` 必须是绑定标志允许的。

**设备丢失后恢复（RFC-0001）。**
- 自己创建的设备：`device_recreate` 用原来的标志（调试层、WARP、低功耗）重新创建。
- 导入的设备：宿主调用 `lnv_gpu_device_lost`，Lunivect 立即释放全部对象和对宿主设备的引用；宿主建好新设备后调用 `lnv_gpu_device_restore_d3d11`。
- 测试：
  - `gpu.d3d11.recover`：WARP 上模拟丢失后恢复，调试层零消息。
  - `gpu.d3d11.embed_removed`：测试扮演宿主，用 D3D11On12 建在 D3D12 WARP 设备上，再用 `ID3D12Device5::RemoveDevice` 真实移除。Lunivect 报告丢失，宿主通知、销毁旧设备（核对 Lunivect 不再持有引用）、建新设备并恢复，之后像素正确。不需要驱动重置，CI 上可以运行。

**测试。**
- `tests/gpu/test_d3d11.c` 默认在 WARP 上运行，设置 `LNV_TEST_D3D11_HARDWARE=1` 改用硬件。用像素断言验证：清屏、uniform、纹理采样与局部更新、索引绘制、裁剪、混合、GPU uniform 缓冲偏移、300 帧临时资源、交换链、嵌入状态。
- 调试层可用时要求它零警告、零错误。
- 测试用的 HLSL 在测试运行时用系统的 `d3dcompiler_47.dll` 编译。

## 10.3 Vulkan 后端（T1-GPU-03，2026-12-03）

实现位于 `src/gpu/vulkan/vulkan.c`，嵌入接口在 `include/lunivect/gpu_vulkan.h`。

**要求**：Vulkan 1.1 以上，加动态渲染（1.3 核心，或 `VK_KHR_dynamic_rendering`），`maxUniformBufferRange` ≥ 64 KiB。
- 设备选择：独显 > 集显 > 虚拟 > 其他；`PREFER_LOW_POWER` 让集显优先；`SOFTWARE` 只选 CPU 设备（lavapipe）；`REQUIRE_HARDWARE` 排除 CPU 设备。退到软件设备时记录警告，与 D3D11 退到 WARP 一致。
- 不需要 Vulkan SDK 就能编译：头文件、volk、VMA 都已入库（DEP-01）。

**调用方式**：
- 只通过 volk 的实例/设备函数表调用 Vulkan，内存由 VMA 分配。
- volk 在 `third_party/volk_impl.cpp` 里放进 C++ 的 `namespace volk` 编译。否则它的全局 `vk*` 符号会和宿主自己链接的 Vulkan 加载器重名：Windows 上会静默绑错，Linux 上会被符号插入覆盖。这个问题在接入时由链接器当场报出。

**资源**：
- 上传内存是持久映射的主机可见缓冲；READBACK 是缓存的主机可见内存，读取前先失效缓存。
- 缓冲和纹理的初始数据先写进暂存缓冲，在下一次 execute 开头录制拷贝。这样独立设备和嵌入设备的上传方式相同（嵌入模式只能录进宿主的命令缓冲）。
- 初始数据拷贝尚未完成就被销毁的对象，后端自己推迟释放：公共层只知道应用自己的使用。

**同步**：
- 图像布局按 mip 跟踪。
- 屏障批量发出：每段连续拷贝前一次；每个渲染通道前一次，事先扫描整个通道，找出要采样的纹理。
- 一批拷贝里，同一缓冲或同一纹理 mip 出现"写后读、写后写、读后写"时拆成新的一批。这个问题是同步验证发现的。
- 屏障一律等待之前的全部工作（`ALL_COMMANDS`、`MEMORY_WRITE`）：保守但简单，对 2D 足够（TD-010）。

**绑定**：
- 每个管线按 group 生成描述符集布局。
- 描述符集从每帧的描述符池分配，帧槽复用时整体重置。
- 绘制前只更新变化过的 group。

**帧**：独立设备每次 execute 录制一个命令缓冲并立即提交；每帧一个 fence，在 `end_frame` 用一次空提交发出信号。

**交换链**：
- surface：Win32（已测试）、Xlib、Wayland、Android（已实现，未测试，KI-021）；XCB 与 Apple 返回 `LNV_ERR_UNSUPPORTED`。
- 图像尺寸跟随 surface 的 `currentExtent`。Win32/X11 上就是窗口客户区大小，`width`/`height` 只在 surface 允许应用自选时生效。
- 呈现模式：caps 报告 FIFO、MAILBOX、IMMEDIATE；surface 不支持时退回 FIFO 并记录信息日志。
- 有 `VK_KHR_present_wait` 时，acquire 前等上一次呈现完成，相当于 D3D11 的帧延迟 1。
- 重建交换链前先 `vkDeviceWaitIdle`（TD-011）。

**嵌入**（05-context §4.1）：
- `lnv_gpu_device_import_vulkan` 包装宿主的设备，Lunivect 从不提交、从不等待。
- 每帧宿主用 `lnv_gpu_vulkan_set_command_buffer` 给出处于录制状态的命令缓冲，并用 `lnv_gpu_frame_completed` 报告完成。
- `lnv_gpu_texture_import_vulkan` 导入宿主图像：每次 submit 开始时假定它处于 `initial_layout`，结束时转换到 `final_layout`。

**测试**：
- 通用渲染测试 `tests/gpu/test_render.c` 在 D3D11 和 Vulkan 上各跑一遍（`gpu.<backend>.*`），包括新增的绕序/剔除测试。
- `test_vulkan.c` 覆盖设备、Win32 交换链，以及 `embed_vulkan`：测试自己扮演 Vulkan 宿主，在宿主的命令缓冲里录制，由宿主读回像素。
- 默认在 lavapipe 上运行；`LNV_TEST_VK_VALIDATION=1` 打开验证层（含同步验证），任何警告或错误都算测试失败（`tests/gpu/render_fx.h`）。
- Golden 的 Vulkan 参考图在 lavapipe 上渲染。与 D3D11（WARP）的参考图相比，7 个场景都没有超出阈值的像素，最大差 1/255。

## 11. 验收（PoC-2 → Phase 1）

- [x] D3D11 与 Vulkan 后端在同一台机器渲染同一 Golden 场景，差异在阈值内。（2026-12-03：lavapipe 上的 Vulkan 与 WARP 上的 D3D11 在 7 个场景中均无超差像素，最大差 1/255；RTX 4070 上 Vulkan 与 lavapipe 参考图在阈值内。D3D11 硬件与 WARP 的比较见 KI-018）
- [ ] Vulkan 验证层、D3D11 调试层在全部测试中零错误零警告（已知驱动误报需登记）。（D3D11：本机 WARP 与 RTX 4070 满足；CI 见 KI-016。Vulkan：本机 lavapipe 与 RTX 4070 在验证层加同步验证下零消息；Linux CI 开验证层，结果见 GPU-03 的 PR；Windows CI 在 lavapipe 上运行，不开验证层，见 KI-022）
- [ ] 稳态帧内 CPU 侧零堆分配。（公共层部分已由 `gpu.frames.steady_state_no_alloc` 在测试后端上验证；后端部分待 GPU-02/03）
- [ ] 2 帧在途下，连续 10 万帧创建/销毁临时纹理无显存增长。（公共层的对象数量与释放时机已由 `gpu.frames.temp_textures_100k` 在测试后端上验证；显存待真实后端）
- [x] 强制设备丢失后恢复（D3D11）。（2026-12-03，RFC-0001：`gpu.d3d11.embed_removed` 用 `ID3D12Device5::RemoveDevice` 真实移除 D3D11On12 设备后恢复，`gpu.d3d11.recover` 模拟丢失后恢复，两者都在 WARP 上运行、像素正确。真实驱动 TDR 下的恢复时间（目标 2 秒）待 App 与 Gallery，由人工用 `dxcap -forcetdr` 测量）
- [ ] 240 Hz 下纯 RHI 测试场景帧时间 P99 ≤ 4.17 ms 且无周期性尖峰（测试机记录见基准规范）。
