# ADR-0012: Metal 后端采用 Objective-C 与 MRC（`-fno-objc-arc`）

- 状态：**Accepted**（2026-12-05，Claude 审查）
- 日期：2026-12-04
- 提出：Neon（T2-MTL-01）

## 背景

Lunivect 在 Apple 平台（macOS，以及后续 iOS）上的原生 GPU 后端为 Metal（ADR-0003、ADR-0002、11-cross-platform §3；不引入 MoltenVK）。按照 ADR-0002，Lunivect 的公共头文件与核心代码坚持纯 C17（同时可作为 C++17 编译），但操作系统/图形后端允许使用平台原生语言（12-build-test-release §1）。实现 `src/gpu/metal/` 之前，必须先锁定两项决策：

1. Metal 后端的实现语言与代码边界（Objective-C `.m` vs `metal-cpp`）；
2. Objective-C 内存管理模式（MRC `-fno-objc-arc` vs ARC `-fobjc-arc`）以及临时自动释放对象的回收边界。

## 方案对比

### 1. Objective-C（`.m`） vs `metal-cpp`（C++）

| 维度 | Objective-C（`.m`） | `metal-cpp`（C++） |
|---|---|---|
| 第三方依赖 | 零额外依赖，直接包含系统 SDK `<Metal/Metal.h>`、`<QuartzCore/CAMetalLayer.h>` | 需引入 Apple `metal-cpp` 头文件包并跟踪 SDK 版本 |
| 窗口与自动释放池集成 | 原生支持 `CAMetalLayer`、`@autoreleasepool`、与 `SDL_Metal_GetLayer` 无缝对接 | 仍需 Objective-C 桥接 `CAMetalLayer` 与 AppKit/Cocoa 视图，无法彻底去掉 `.m` |
| API 覆盖与时效性 | 与 Xcode SDK 100% 同步（含 `MTLCounterSampleBuffer`、stage boundary 采样等） | 对新特性偶有滞后 |
| 运行时与体积 | 直接调用系统 `libobjc`（macOS/iOS 进程必然加载），不拉入 C++ 标准库 | 需编译 C++ 包装层 |

### 2. MRC（`-fno-objc-arc`） vs ARC（`-fobjc-arc`）

Lunivect GPU 后端的对象模型由公共层决定（`docs/architecture/07-memory-and-lifetime.md`、`src/gpu/common/`）：

- 所有后端状态与资源记录（设备、缓冲、纹理、采样器、着色器库、管线、交换链、帧槽）都存放在用 **`lnv_alloc` / `lnv_free`** 分配的纯 C 结构体中，通过 `memset` 清零，并由公共层按帧延迟销毁（`lnv_gpu_retire_frame_`）；
- 稳态帧录制要求**零 CPU 堆分配**且生命周期完全确定。

| 维度 | MRC（`-fno-objc-arc`） | ARC（`-fobjc-arc`） |
|---|---|---|
| C 结构体存储 Metal 对象 | **直接存放**强类型 Objective-C 指针（`id<MTLDevice>`、`id<MTLBuffer>`、`CAMetalLayer *`），结构体仍为普通 C 结构（trivial），可用 `lnv_alloc`/`memset`/`lnv_free` 管理 | 较新 Clang（Xcode 10 起）虽允许在 `.m` 中的 C 结构体里放 `__strong` 对象字段，但结构体随之变为 non-trivial：不能再用 `memset`/`memcpy`，也不能直接用 `lnv_alloc`/`lnv_free` 管理，必须手写初始化与析构，且 `.c` 翻译单元看不到该结构体；若要规避，字段就得退化为 `void *` / `CFTypeRef` |
| 桥接样板与错误风险 | 零桥接转换；遵循 Cocoa 命名规则（`new*` / `retain` 配对 `release`），统一封装 `LNV_MTL_RELEASE(x)`（与 D3D11 的 `LNV_D3D_RELEASE(x)` 同构） | 每个创建、查询、绑定、销毁点都要手写 `__bridge` / `__bridge_retained` / `__bridge_transfer`，实质上仍在手动维护引用计数，且不平衡的桥接转换更隐蔽 |
| 与延迟销毁模型的匹配 | 1:1 对应：`*_create` 持有 +1，`*_destroy` / `device_release` 在 GPU 帧完成后 `release` | 需在 `*_destroy` 中显式 `__bridge_transfer` 交回 ARC 释放，并额外防御 `memset`/`memcpy` 破坏未桥接字段 |
| 热路径开销 | 无编译器隐式插入的 `objc_retain` / `objc_release` | 每次局部指针拷贝与协议转换可能引入隐式 retain/release 流量 |
| 临时对象（autoreleased） | 需在入口边界显式包裹 `@autoreleasepool` | 同样需在非主 RunLoop 线程/无头循环的每帧边界包裹 `@autoreleasepool`（否则 `commandBuffer`、`nextDrawable`、`MTLRenderPassDescriptor` 等自动释放对象仍会积压） |

## 决策

1. **严格限定 Objective-C 边界**：
   - Objective-C（`.m`）只允许出现在 `src/gpu/metal/` 及 Apple 平台专用的 GPU 测试代码（`tests/gpu/`）中；
   - `CMakeLists.txt` 仅在 `APPLE` 平台上启用 `OBJC` 语言；
   - 所有公共头文件（`include/lunivect/gpu.h`、`include/lunivect/backend/gpu.h` 以及后续导入宿主设备/纹理的 `include/lunivect/gpu_metal.h`）保持**纯 C17 / C++17**，不得 `#include`/`#import` 任何 Apple/Metal/Cocoa/QuartzCore 系统头（与仓库守卫第 4 项一致，原生对象以不透明 `void *` 传递）。
2. **采用 MRC（`-fno-objc-arc`）**：
   - Lunivect 自己的所有 `.m` 目标均在编译选项中显式开启 `-fno-objc-arc` 与 `-fvisibility=hidden`，并在 `LNV_WARNINGS_AS_ERRORS=ON` 下零警告通过；
   - 后端 C 结构体直接保存强类型 Metal/QuartzCore 协议与类指针，通过统一的 `LNV_MTL_RELEASE(x)` 宏在资源销毁与 `device_release` 时配对释放，与公共层的按帧延迟销毁 1:1 对应；
   - 宿主导入的对象（`MTLDevice`、`MTLTexture`、`CAMetalLayer` 等）在导入时显式 `retain`，销毁包装器时 `release`，不干预宿主自身的所有权。
3. **强制 `@autoreleasepool` 边界**：
   - 每个可能产生 autoreleased 临时对象的后端入口——特别是 `begin_frame` / `execute` / `end_frame`、`swapchain_acquire` / `swapchain_present`、`shader_create` / `pipeline_create`——都必须在函数体或每次提交外层包裹 `@autoreleasepool { ... }`，确保 `commandBuffer`、`renderCommandEncoder`、`nextDrawable`、`MTLRenderPassDescriptor`、`NSError` 等临时对象在离开调用前确定性排空，避免在无 Cocoa RunLoop 的无头测试或嵌入宿主中累积内存。
4. **链接与框架依赖**：
   - `Lunivect::GPU` 在 Apple 平台仅链接 `-framework Metal`、`-framework QuartzCore`、`-framework Foundation`；AppKit 仅由平台层或需要创建测试窗口的测试程序链接，离屏 GPU 库本身不依赖 AppKit。

## 后果

- **正面**：
  - 零第三方包装库依赖，直接对齐 Apple 官方 Metal SDK；
  - Metal 后端的内存管理模型与 D3D11 后端（COM `AddRef`/`Release`）和 Vulkan 后端（显式 `vkDestroy*`）完全同构，便于跨后端审查与维护；
  - 公共头文件与非 Apple 平台的 C17/C++17 构建完全不受 Objective-C 影响。
- **代价与约束**：
  - 编写 `src/gpu/metal/*.m` 时必须严格遵守 Cocoa 内存命名约定（`alloc`/`new`/`copy`/`mutableCopy` 返回 +1 需 `release`；工厂方法返回 autoreleased，存入结构体前必须 `retain`），并在代码审查与 macOS ASan/Leaks 下核验；
  - 合并发行版（`tools/amalgamate`）在后续接入 Metal 时，需要为 Apple 平台生成独立的 `backends/lunivect_gpu_metal.m` 并在说明文档中标注以 `-fno-objc-arc` 编译；
  - 没有本地 Mac 真机时，编译与运行验证完全以 GitHub Actions `macos-latest` CI 为准（探测结果决定运行验收范围，见 T2-MTL-01 PR 1）。
