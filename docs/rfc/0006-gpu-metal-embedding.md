# RFC-0006: Metal 后端的公共接口：嵌入宿主设备、导入纹理与原生访问

- 状态：Accepted（2026-12-05）
- 作者：Claude
- 审查者：负责人授权 Claude 决定技术方向（DECISIONS.md 2026-12-04）；非作者的技术复核由实现者 Neon 在 T2-MTL-01 中完成，发现问题走修订
- 关联任务 / ADR：T2-MTL-01；ADR-0003（自有 RHI 后端）、ADR-0012（Metal 用 Objective-C + MRC）；05-context-and-embedding §3、§4.1、§4.2；RFC-0001（设备丢失）

## 动机

T2-MTL-01 要交付"设备创建与导入"。独立设备（Standalone）不需要新的公共 API：
- `lnv_gpu_device_create` 选 `LNV_GPU_BACKEND_METAL` 即可；
- 交换链用 Core 已有的 `LnvNativeSurface`（`LNV_NATIVE_SURFACE_COCOA`：`NSView*` 与可选的 `CAMetalLayer*`）。

嵌入模式（Embedded）需要以下公共声明，与 `gpu_d3d11.h`、`gpu_vulkan.h` 对应：
- 导入宿主的 `MTLDevice`；
- 录制进宿主的 `MTLCommandBuffer`；
- 导入宿主的 `MTLTexture`；
- 拿到 Lunivect 自己的 Metal 对象。

13-repo-layout 早就为它留了 `include/lunivect/gpu_metal.h` 这个位置，但签名一直没定。按 AGENTS §4，公共头文件的改动要先有 RFC。

## 详细设计

### 头文件的约束（ADR-0012）

`include/lunivect/gpu_metal.h` 保持纯 C17/C++17：
- 不包含任何 Apple 系统头文件；
- 原生对象一律用 `void *` 传，注释写明它实际是哪种 Objective-C 类型；
- 只在 Apple 平台、编入 Metal 后端时提供定义，其他平台包含这个头文件可以编译，但链接不到这些函数（与 `gpu_d3d11.h` 的处理一样）。

### 新增声明

```c
/* Import flags: none yet; must be 0. */

typedef struct LnvGpuMetalImport {
    uint32_t size;                 /* = sizeof(LnvGpuMetalImport) */
    void *device;                  /* id<MTLDevice>: retained while imported, released on destroy */
    uint32_t flags;                /* 0 */
} LnvGpuMetalImport;

/**
 * Wrap a host's Metal device (Embedded mode, 05-context §4.1). Lunivect never creates a command
 * queue, never commits and never waits: in every frame it records into the command buffer the host
 * passes to lnv_gpu_metal_set_command_buffer, and the host reports completion with
 * lnv_gpu_frame_completed (from the owner thread; a completed handler of the host's must forward it).
 * Swapchains are the host's business: lnv_gpu_swapchain_create returns LNV_ERR_UNSUPPORTED; to draw
 * into a drawable, import its texture (lnv_gpu_texture_import_metal).
 * @param desc Optional (frames_in_flight, upload_ring_size); backend and flags are ignored.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the device lacks what Lunivect needs:
 *         MTLGPUFamilyMac2 on macOS, MTLGPUFamilyApple4 on iOS), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Lunivect retains `device` until lnv_gpu_device_destroy. The host must make the GPU idle
 *            (every command buffer that holds Lunivect's work completed) before lnv_gpu_device_destroy.
 * @thread owner thread of `ctx`
 */
LNV_API LnvResult lnv_gpu_device_import_metal(LnvContext *ctx, const LnvGpuMetalImport *import,
                                              const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device);

/**
 * Embedded mode: the command buffer the open frame records into (id<MTLCommandBuffer>, borrowed).
 * Call after lnv_gpu_begin_frame and before the frame's first lnv_gpu_submit; it may be replaced
 * within the frame. Lunivect creates and ends its own render and blit encoders on it during
 * lnv_gpu_submit and lnv_gpu_end_frame, so no encoder of the host's may be open on it during those
 * calls. The host commits it after lnv_gpu_end_frame (or later), never before.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, or not an imported Metal device),
 *         LNV_ERR_PRECONDITION (no open frame).
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_metal_set_command_buffer(LnvGpuDevice *device, void *command_buffer);

/**
 * Embedded mode, after lnv_gpu_device_lost: adopt the host's new device and recreate every live
 * object on it (RFC-0001, 05-context §4.2). Imported textures must have been destroyed first.
 * @return LNV_OK; LNV_ERR_INVALID_ARGUMENT; LNV_ERR_PRECONDITION (lnv_gpu_device_lost was not called,
 *         a frame is open, or imported textures are still alive); LNV_ERR_UNSUPPORTED (not an imported
 *         Metal device, or the new device lacks what Lunivect needs: then it stays lost, nothing leaks).
 * @ownership As lnv_gpu_device_import_metal for the new device; the old one is released.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_device_restore_metal(LnvGpuDevice *device, const LnvGpuMetalImport *import);

typedef struct LnvGpuMetalTextureImport {
    uint32_t size;                 /* = sizeof(LnvGpuMetalTextureImport) */
    void *texture;                 /* id<MTLTexture>: retained while imported, released on destroy */
    LnvGpuTextureUsage usage;      /* RENDER_TARGET, SAMPLED, COPY_SRC, COPY_DST; within what the texture allows */
    const char *debug_name;        /* optional, copied */
} LnvGpuMetalTextureImport;

/**
 * Wrap a texture of this device as a Lunivect texture; works on standalone and imported Metal
 * devices. It must be MTLTextureType2D, one sample, in a pixel format Lunivect knows; the format,
 * size and mip count are read from the texture. `usage` must be allowed by the texture:
 * RENDER_TARGET needs MTLTextureUsageRenderTarget, SAMPLED needs MTLTextureUsageShaderRead, and a
 * framebufferOnly texture (a CAMetalLayer drawable by default) allows RENDER_TARGET only.
 * Destroy with lnv_gpu_texture_destroy: that releases Lunivect's reference, never more.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not a Metal device, another device's
 *         texture, an unknown pixel format, another texture type or sample count, or `usage` not allowed),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
 * @thread owner thread
 */
LNV_API LnvResult lnv_gpu_texture_import_metal(LnvGpuDevice *device, const LnvGpuMetalTextureImport *import,
                                               LnvGpuTexture *out_texture);

/* Native objects (borrowed, not retained); NULL if `device` is not a Metal device. */
LNV_API void *lnv_gpu_metal_device(const LnvGpuDevice *device);          /* id<MTLDevice> */
LNV_API void *lnv_gpu_metal_command_queue(const LnvGpuDevice *device);   /* id<MTLCommandQueue>; NULL when imported */
```

### 语义

- **所有权**：
  - 导入的设备和纹理都在导入时 `retain`，销毁时 `release`（ADR-0012 第 2 条，与 D3D11 导入时 `AddRef` 一致）；
  - `set_command_buffer` 的命令缓冲是借用的，Lunivect 只在本帧内使用，不 `retain`。
- **帧完成**：
  - 嵌入模式与 Vulkan 嵌入一致：由宿主调用 `lnv_gpu_frame_completed` 报告；
  - 独立设备由后端自己跟踪：保留每帧最后一个命令缓冲（`retain`），在属主线程查询它的 `status`；需要等待时调用 `waitUntilCompleted`。不使用完成回调，这样没有跨线程写入（08-threading），也不用在 MRC 下管理 block 的生命周期。
- **编码器**：
  - Lunivect 每次 `lnv_gpu_submit` 按需创建渲染、blit 编码器，并在返回前全部结束；
  - 上传（`texture_update`、初始数据、`buffer_update`）在帧内第一次执行时录进同一个命令缓冲（与 Vulkan 嵌入的做法相同）。
- **嵌入模式下的交换链**：`lnv_gpu_swapchain_create` 返回 `LNV_ERR_UNSUPPORTED`。宿主要往 drawable 上画，就每帧导入 `drawable.texture`，用完后销毁。
  - 后端用空闲链表复用纹理包装结构，所以每帧导入、销毁在稳态下不分配堆内存；测试计划里有计数分配器的检查。
- **设备丢失**：
  - 独立设备：命令缓冲以设备移除类错误结束时，按 RFC-0001 走 `LNV_ERR_DEVICE_LOST` → `lnv_gpu_device_recover`；`device_release`/`device_recreate` 在新的系统默认设备上重建对象；
  - 嵌入设备：宿主调用 `lnv_gpu_device_lost` 和 `lnv_gpu_device_restore_metal`；`lnv_gpu_device_recover` 返回 `LNV_ERR_UNSUPPORTED`（与 D3D11 嵌入一致）。
- **`LNV_GPU_DEVICE_DEBUG`**：Metal 的 API 验证层只能由进程启动前的环境变量打开（`MTL_DEBUG_LAYER=1`，着色器验证是 `MTL_SHADER_VALIDATION=1`），运行时打不开。这个标志在 Metal 上只打开 Lunivect 自己的额外检查和调试名。CI 的 macOS 任务在测试步骤里设置这两个环境变量。
- **`LNV_GPU_DEVICE_SOFTWARE`**：Metal 没有软件设备，带这个标志创建 Metal 设备返回 `LNV_ERR_UNSUPPORTED`。测试夹具在 Metal 上不加这个标志。
- **GPU 计时**：T2-MTL-01 不实现，原因见 KI-038。Metal 设备的 `timestamp_queries` 为 false。2026-12-31 起独立设备能量整帧（`LNV_GPU_FEAT_FRAME_TIMING`），导入的设备不能：命令缓冲是宿主的。

## 兼容性

- 只新增头文件和函数，不改动已有的声明与 ABI。
- 合并发行版加入 `lunivect_gpu_metal.h` 与 `backends/lunivect_gpu_metal.m`，后者用 `-fno-objc-arc` 编译（ADR-0012）。

## 备选方案

| 方案 | 为何未选 |
|---|---|
| 头文件里用 `@class`/`@protocol` 前置声明，直接写 `id<MTLDevice>` | C 和 C++ 的翻译单元不能包含 Objective-C 语法，违反 ADR-0002 与 ADR-0012 的纯 C 头文件约束 |
| 嵌入模式下由 Lunivect 给宿主的命令缓冲加完成回调，宿主不用报告完成 | 回调在 Metal 的内部线程上运行，宿主销毁设备时回调可能还没执行完，要么等待，要么冒释放后使用的风险；与 Vulkan 嵌入的"宿主报告"保持一致更简单，也更好测 |
| 嵌入模式也接受宿主的 `MTLCommandQueue`，由 Lunivect 自己提交 | 与 05 §4.1 的契约（Lunivect 不提交）不符，宿主也就没法控制提交顺序和与自己渲染的同步 |
| 导入纹理时由调用方声明格式和尺寸（像 Vulkan 的导入那样） | Metal 可以从纹理对象本身读出这些信息，让调用方再声明一遍只会多一个出错点（D3D11 的导入也是读出来的） |
| 提供 `lnv_gpu_metal_texture_replace` 每帧换掉导入纹理底下的 drawable | 先用空闲链表让每帧导入、销毁不分配；测量表明不够时再加 |

## 测试计划（T2-MTL-01，macOS CI 上运行）

- 独立设备：共用的渲染测试、Golden、纹理数组、设备丢失（`simulate_loss` 与 `recover`）、交换链（`NSWindow` + `CAMetalLayer`）。
- 嵌入模式（新增 `tests/gpu/test_metal.m`，测试宿主自己创建 `MTLDevice`、命令队列和离屏纹理）：
  - 导入设备与纹理，录制进宿主的命令缓冲，宿主提交、等待完成后报告，检查像素；
  - 一帧之内换一次 `set_command_buffer`；
  - 每帧导入、销毁一个纹理，用计数分配器检查稳态零分配；
  - 错误：另一个设备的纹理、`2DArray` 纹理、多重采样纹理、framebufferOnly 纹理请求 SAMPLED、未知像素格式、没有开帧时 `set_command_buffer`、嵌入设备上创建交换链；
  - `lnv_gpu_device_lost` 之后 `restore_metal`，用新的 `MTLDevice` 继续渲染（在同一台机器上可以对同一个物理设备再调一次 `MTLCreateSystemDefaultDevice`）；
  - 原生访问：独立设备上 `command_queue` 非 NULL，嵌入设备上为 NULL。
- 用 `MTL_DEBUG_LAYER=1` 运行时，API 验证层没有报错。

## 未决问题

- iOS（UIKit 视图、`MTLGPUFamilyApple4` 起）的细节随 iOS 平台任务确定，本 RFC 只保证接口在 iOS 上也适用。
- 从宿主的 `MTLSharedEvent` 读取完成情况，代替宿主报告：等有宿主需要时再加。
