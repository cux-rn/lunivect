# 05 · Context 模型、Standalone/Embedded 双形态与源码集成

> 状态：Phase 0 草案 · 2026-12-01 · 对应补充要求 §1–17 · 相关 ADR：ADR-0007
> 目标："既能像 Qt 一样开发完整的独立应用，也能像 Dear ImGui 一样融合进现有源码和原生二进制文件。"

## 1. Context 模型

### 1.1 原则

1. **没有可变全局状态**。所有状态挂在显式对象上，最上层是 `LnvContext`。
2. 允许多个 `LnvContext` 同时存在于一个进程（例如：宿主程序中两个互不相关的插件各自嵌入 Lunivect）。
3. 进程级状态只允许两类：①只读常量表（Unicode 数据、内置着色器字节码、版本信息）；②**由宿主显式初始化**的平台单例（见 §1.4）。

### 1.2 LnvContext 拥有什么

| 内容 | 说明 | 是否可由宿主提供 |
|---|---|---|
| 分配器 `LnvAllocator` | 所有堆分配的唯一入口 | ✓ |
| 日志接收器 `LnvLogSink` | 结构化日志（级别、模块、消息、源位置） | ✓ |
| 错误状态 | 每 Context 每线程一条"最后错误详情" | — |
| 任务执行器 `LnvJobExecutor` | 后台任务（解码、字形光栅化、文件 IO） | ✓（宿主可接管，Lunivect 不自建线程） |
| 文件系统提供者 `LnvFileSystem` | 资源读取；可接到宿主的资源包 | ✓ |
| 时间源 `LnvTimeSource` | 默认系统单调时钟 | ✓（宿主引擎时钟） |
| 模块子系统注册表 | Text 的字体库、Render2D 的图集等按需创建 | — |

```c
typedef struct LnvContextDesc {
    uint32_t              size;        /* = sizeof(LnvContextDesc)，用于 ABI 演进 */
    const LnvAllocator   *allocator;   /* NULL = 系统 malloc/free 包装 */
    const LnvLogSink     *log;         /* NULL = 默认（Debug 输出到 stderr，Release 静默） */
    const LnvJobExecutor *jobs;        /* NULL = 不使用后台线程，所有工作在调用线程同步完成 */
    const LnvFileSystem  *fs;          /* NULL = 原生文件系统 */
    const LnvTimeSource  *time;        /* NULL = 系统单调时钟 */
    uint32_t              flags;       /* LNV_CONTEXT_DEBUG_CHECKS 等 */
} LnvContextDesc;

LNV_API LnvResult lnv_context_create(const LnvContextDesc *desc, LnvContext **out_ctx);
LNV_API void      lnv_context_destroy(LnvContext *ctx);  /* 前置条件：所有子对象已销毁，否则 Debug 断言并报告泄漏清单 */
```

### 1.3 线程归属

- 一个 `LnvContext` 及其创建的 UI/Render2D 对象**属于创建它的线程**（owner thread）。跨线程调用在 Debug 构建中断言，在 Release 中是未定义行为（文档明示）。
- 明确标注为 `[any-thread]` 的函数（例如向 UI 投递消息 `lnv_ui_post`、音频命令队列）可从任意线程调用。
- 不同 Context 之间相互独立，可分别位于不同线程。
- 共享对象必须显式声明：例如 `LnvFontCollection` 可被多个 Context 只读共享（引用计数 + 不可变），`LnvGpuDevice` 只能被同一线程上的多个 Context 共享。

### 1.4 平台单例

SDL3 的初始化、Windows 的 COM 套间、Android 的 Activity 都是进程/线程级的。规则：

- Standalone：`App` 模块负责平台初始化，一个进程最多一个 `LnvApp`。
- Embedded：**Lunivect 不调用** `SDL_Init`、`CoInitializeEx`、`OleInitialize`。需要 COM 的功能（TSF 输入法、UIA 无障碍、Media Foundation）要求宿主线程已初始化 COM；未初始化时相关功能返回 `LNV_ERR_PRECONDITION` 并给出说明，而不是替宿主初始化。

## 2. 两种宿主形态

| 方面 | Standalone（`App` 模块） | Embedded（宿主驱动） |
|---|---|---|
| 窗口 | Lunivect 创建（经 Platform 后端） | 宿主提供原生窗口或只提供渲染目标 |
| 消息循环 | `lnv_app_run()` 或 `lnv_app_poll()` | 宿主自己的循环，逐个推送 `LnvEvent` |
| GPU 设备 | Lunivect 创建 | 宿主创建，Lunivect 导入（借用） |
| 交换链 / Present | Lunivect 管理 | 宿主管理；Lunivect 只往宿主给定的目标绘制 |
| 帧节奏 | Lunivect 帧调度器 | 宿主决定何时调用 `update/render` |
| 线程 | 主线程 + 可选工作线程 | 宿主线程；若宿主不提供执行器则不创建线程 |
| 内存分配 | 可选自定义 | 通常由宿主提供 |

两种形态共享 100% 的 UI、Layout、Render2D、Text 代码，差异只在 `App` 模块与 `Platform/Host` 后端。

## 3. 宿主资源所有权

### 3.1 借用（Borrowed）与拥有（Owned）

每个导入函数都标注所有权。规则：

1. **借用的宿主对象，Lunivect 永不销毁**。对于 COM/Objective-C 引用计数对象，Lunivect 可以在持有期间 `AddRef/retain`，并在对应 `destroy` 时 `Release/release`——净引用计数变化为零。
2. 宿主必须保证被借用对象在对应 Lunivect 对象销毁前保持有效（例如 `lnv_gpu_device_destroy` 返回前不得销毁 `ID3D11Device`）。
3. Lunivect 创建的对象由 Lunivect 销毁；宿主不得对 `lnv_gpu_texture_native_handle()` 返回的原生指针调用 Release。

### 3.2 导入接口（GPU 部分，示意）

```c
typedef struct LnvGpuD3D11Import {
    uint32_t             size;
    ID3D11Device        *device;          /* 借用 */
    ID3D11DeviceContext *immediate_ctx;   /* 借用；Lunivect 在调用线程上录制 */
    uint32_t             flags;           /* LNV_GPU_IMPORT_PRESERVE_STATE 等 */
} LnvGpuD3D11Import;

LNV_API LnvResult lnv_gpu_device_import_d3d11(LnvContext *ctx, const LnvGpuD3D11Import *imp,
                                              LnvGpuDevice **out_device);

typedef struct LnvGpuVulkanImport {
    uint32_t          size;
    VkInstance        instance;           /* 借用 */
    VkPhysicalDevice  physical_device;
    VkDevice          device;             /* 借用 */
    uint32_t          queue_family;
    VkQueue           queue;              /* 借用；提交由宿主完成，见 §4 */
    PFN_vkGetInstanceProcAddr get_instance_proc_addr;
    uint32_t          api_version;        /* 宿主创建设备时使用的版本 */
    const char *const *enabled_device_extensions; uint32_t enabled_device_extension_count;
} LnvGpuVulkanImport;

LNV_API LnvResult lnv_gpu_device_import_vulkan(LnvContext *ctx, const LnvGpuVulkanImport *imp,
                                               LnvGpuDevice **out_device);

/* 把宿主的纹理/渲染目标包装为 Lunivect 句柄（借用） */
LNV_API LnvResult lnv_gpu_texture_import_d3d11(LnvGpuDevice *dev, ID3D11Texture2D *tex,
                                               LnvGpuTextureUsage usage, LnvGpuTexture *out_tex);
LNV_API LnvResult lnv_gpu_texture_import_vulkan(LnvGpuDevice *dev, const LnvGpuVulkanImageImport *img,
                                                LnvGpuTexture *out_tex);
```

导入设备时 Lunivect 会检查所需能力（特性级别、扩展、格式支持），缺失时返回 `LNV_ERR_UNSUPPORTED` 并通过日志列出缺失项。

**已实现（2026-12-03，Vulkan）**：见 `include/lunivect/gpu_vulkan.h`，与上面示意的差别：
- `lnv_gpu_device_import_vulkan` 同样多一个可选参数 `desc`；
- 没有 `VkQueue` 字段：Lunivect 从不提交，只需要队列族；
- 增加 `flags`：宿主声明自己启用了哪些特性。Vulkan 无法事后查询设备启用的特性，其中动态渲染是必需的；
- 宿主每帧用 `lnv_gpu_vulkan_set_command_buffer(dev, cmd)` 交出命令缓冲，取代 §4 示意里的 `vk_command_buffer` 字段；
- `lnv_gpu_texture_import_vulkan` 已实现，按 §4.1 的约定使用初始/最终布局；
- 测试 `gpu.vulkan.embed_vulkan` 由测试扮演宿主，在验证层（含同步验证）下零消息。

**已实现（2026-12-02）**：`lnv_gpu_device_import_d3d11(ctx, &import, desc, &dev)`，见 `include/lunivect/gpu_d3d11.h`。
- 比上面的示意多一个可选参数 `desc`，用于在途帧数和上传环大小。
- D3D11 类型在头文件中只做 struct 前向声明，所以包含它不会引入 `<d3d11.h>`。
- 导入时会 AddRef 宿主的设备和上下文，销毁 Lunivect 设备时全部 Release；测试验证宿主设备的引用计数复原。
- `lnv_gpu_texture_import_d3d11` 尚未实现。

### 3.3 其他宿主资源

| 资源 | 接口 | 所有权 |
|---|---|---|
| 原生窗口 | `LnvNativeSurface`（HWND / NSView / ANativeWindow / wl_surface+wl_display / X11 Window+Display*） | 借用 |
| 内存分配器 | `LnvAllocator` | 借用；必须线程安全或由宿主保证单线程 |
| 输入事件 | `lnv_ui_push_event(ui, const LnvEvent*)` | 值拷贝 |
| 剪贴板/光标/IME 区域 | `LnvUiHostServices` 回调表 | 借用 |
| 时钟 | `LnvTimeSource` | 借用 |
| 任务执行器 | `LnvJobExecutor` | 借用 |

## 4. Embedded 帧协议

```c
/* 每帧，宿主线程上： */
lnv_ui_begin_frame(ui, &(LnvUiFrameInfo){
    .size = sizeof(LnvUiFrameInfo),
    .time_ns = host_now_ns,                 /* 宿主时间，单调递增 */
    .viewport = { width_px, height_px },
    .content_scale = dpi_scale,
});
for (each host input event) lnv_ui_push_event(ui, &translated_event);
lnv_ui_update(ui);                           /* 事件分发、动画、样式、布局 */

LnvRender2DFrame *frame;
lnv_render2d_begin(r2d, &(LnvRender2DTarget){ .texture = host_backbuffer_handle }, &frame);
lnv_ui_draw(ui, frame);                      /* 录制显示列表 */
lnv_render2d_end(r2d, frame, &(LnvGpuExternalCommands){
    /* D3D11：NULL，直接在导入的 immediate context 上录制
       Vulkan：宿主提供处于录制状态的 VkCommandBuffer，以及目标图像的初始/最终布局 */
    .vk_command_buffer = host_cmd,
    .vk_initial_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    .vk_final_layout   = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
});
/* 宿主随后自行提交、Present */
```

### 4.1 每个后端的状态契约

| 后端 | 契约 |
|---|---|
| D3D11 | 默认 `PRESERVE_STATE`：录制前保存、录制后恢复 Lunivect 触及的全部管线状态（IA/VS/PS/RS/OM/采样器/常量缓冲/SRV/视口/裁剪），与 ImGui dx11 后端做法一致。可选 `ASSUME_DIRTY`：不保存恢复，宿主承诺之后会重设状态（更快）。 |
| Vulkan | Lunivect 在宿主命令缓冲中录制一个完整的渲染段（dynamic rendering 或自建 render pass），只对宿主声明的目标图像做布局转换，从声明的初始布局转换到声明的最终布局。不提交、不等待队列。Lunivect 自身的上传通过同一命令缓冲完成，或通过宿主提供的上传回调。帧内资源回收依赖宿主调用 `lnv_gpu_frame_completed(dev, frame_id)` 告知 GPU 完成进度。 |
| Metal | 宿主提供 `id<MTLCommandBuffer>` 与 `MTLRenderPassDescriptor`/目标纹理；Lunivect 创建并结束自己的 render command encoder。 |
| D3D12 | 随 D3D12 后端交付（见 R-13）：宿主提供 `ID3D12GraphicsCommandList` 与目标资源当前状态；Lunivect 使用自己的描述符堆并在结束时恢复宿主的描述符堆绑定。 |

所有契约都有自动化测试：测试宿主在 Lunivect 绘制前后读取并比较完整管线状态（D3D11）或用验证层检查布局（Vulkan）。

### 4.2 设备丢失（Embedded）

宿主检测到设备丢失时调用 `lnv_gpu_device_lost(dev)`，Lunivect 释放所有 GPU 对象但保留 CPU 侧描述；宿主重建设备后调用 `lnv_gpu_device_restore_*(dev, new_import)`，Lunivect 重建资源。Standalone 模式下 App 模块自动完成这一流程。

**实现（RFC-0001，2026-12-03）**：
- D3D11：`lnv_gpu_device_restore_d3d11`。`lnv_gpu_device_lost` 返回时 Lunivect 已不再持有宿主设备的任何引用（测试核对引用计数），宿主可以立即销毁旧设备。
- 宿主导入的纹理属于旧设备，恢复前要销毁，恢复后在新设备上重新导入。
- 缓冲和纹理的内容不恢复，内容的所有者在 `lnv_gpu_device_generation` 变化后重新上传。
- Vulkan 的恢复是 Phase 2。
- 自己创建的设备（Standalone）调用 `lnv_gpu_device_recover`；App 模块（T1-APP-01）会在检测到丢失后自动调用它。

## 5. 三种开发方式与发行形式

| 方式 | 交付物 | 适用 |
|---|---|---|
| 静态库 | `lunivect_<module>.lib/.a` + 头文件 + CMake 包配置 | 单文件发布、LTO |
| 动态库 | `lunivect.dll/.so/.dylib`（按配置可单库或分模块）+ 导入库 | 多进程共享、插件、LGPL 依赖并存 |
| 源码集成 | 源码树（`add_subdirectory`）或**合并发行版** | 嵌入现有工程、无 CMake 的构建系统 |

### 5.1 合并发行版（Amalgamation）

- **由工具自动生成，禁止手工维护**：`tools/amalgamate/` 读取同一源码树，按配置档拼接，生成物带源码树提交哈希与生成参数。
- 产物：

```
lunivect-<version>-amalgamated/
├── lunivect.h               # 全部启用模块的公共 API
├── lunivect.c               # 自有 C17 代码（Core + 选定模块）
├── lunivect_config.h        # 用户可编辑：模块开关、后端开关、断言、分配器
├── backends/
│   ├── lunivect_gpu_d3d11.c
│   ├── lunivect_gpu_vulkan.c
│   ├── lunivect_gpu_metal.m
│   ├── lunivect_platform_sdl3.c
│   ├── lunivect_platform_win32.c     # 若已实现
│   ├── lunivect_platform_android.c
│   └── lunivect_platform_host.c      # Embedded 用的无操作系统依赖后端
├── third_party/             # 未合并的依赖源码，原样保留各自 LICENSE
│   ├── freetype/  harfbuzz/ (harfbuzz.cc, C++)  sheenbidi/  libunibreak/  volk/  vma/ (C++)
└── THIRD_PARTY_NOTICES.txt  # 由依赖清单自动生成
```

- 配置档：`render2d`（Core+GPU+Render2D）、`ui`（+Text+Animation+UI+Layout runtime）、`full`。
- **CI 门禁**：每次提交生成三种配置档的合并发行版，分别以 C17 与 C++17 编译（MSVC、clang、gcc），对合并版运行与源码树相同的测试集；生成过程必须可复现（两次生成字节一致）。
- 第三方依赖不并入 `lunivect.c`：保持许可证边界清晰，并且 HarfBuzz/VMA 是 C++。
- **实现（T1-AMAL-01）**：`tools/amalgamate/amalgamate.py --profile core|render2d --out DIR`。
  - Phase 1 的配置档：`core`（Core）、`render2d`（Core + GPU；Render2D 还不存在）。`ui`、`full` 等模块写好后加入。
  - 源文件顺序取自各模块 `CMakeLists.txt` 的 `LNV_<MODULE>_SOURCES`；内部头文件只内联一次，带 `#line` 指回源码；不含日期和绝对路径，两次生成逐字节相同。
  - 后端是独立文件 `backends/lunivect_gpu_<name>.c`；第三方依赖按 `third_party/MANIFEST.json` 的 `modules` 原样复制，声明只列这些依赖；`AMALGAMATION.txt` 写源码提交和构建说明（Vulkan 需要的宏与包含目录）。
  - Linux/Android 需要的 `_GNU_SOURCE` 由生成的 `.c` 文件自己定义（源码树里由 CMake 定义）。
  - 含 Text 模块（彩色字形）的合并发行版：`color_glyph.c` 已内嵌 `#pragma STDC FP_CONTRACT OFF`（Clang）与 `#pragma fp_contract(off)`（MSVC）；**GCC 用户**需在编译 `lunivect.c` 时显式加 `-ffp-contract=off`，以保持与源码树一致的跨平台浮点确定性（ADR-0005 决策 15）。
  - 测试（`tests/amalgamation/`）：构建时生成 `render2d`，只用生成的文件建库，Core 单元测试与 GPU 测试（含 D3D11、Vulkan 渲染）链接它运行（`amal.*`）；同样的文件再以 C++17 编译；`amal.reproducible` 两次生成比对。MSVC、clang 用各自的预设在 CI 上跑；gcc 由 Linux 任务覆盖。

### 5.2 符号可见性、LTO 与裁剪

- `LNV_API` 宏：动态库构建时为 `__declspec(dllexport)` / `__attribute__((visibility("default")))`，使用方为 `dllimport`；静态库与源码集成时为空。
- 默认 `-fvisibility=hidden`；只导出公共 API。
- 支持 `-flto` / `/GL /LTCG`；编译选项 `-ffunction-sections -fdata-sections` + 链接 `--gc-sections` / `/OPT:REF /OPT:ICF`，未使用的控件与图元在静态链接时被剥离。
- 控件注册采用**显式注册**（`lnv_ui_register_widget_button(ui)` 或 `lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC)`），不依赖静态构造器——否则链接器无法剥离未使用控件，且 C 中也没有可移植的静态构造器。

### 5.3 布局预编译

Studio 与 `layoutc` 是开发工具。最终应用可选：

| 形式 | 运行时需要 | 优点 |
|---|---|---|
| `.lnvl` 文本 | Layout syntax + runtime | 热重载、开发期 |
| `.lnvlb` 二进制 | 仅 runtime 中的二进制加载器 | 加载快、体积小、攻击面小（无文本解析器） |
| 生成的 C 代码 | 无需 Layout 模块 | 零解析；链接器可剥离 |

发布配置建议关闭 `LNV_LAYOUT_SYNTAX`。

## 6. Android 集成形态

| 形态 | 支持 | 说明 |
|---|---|---|
| NDK 源码集成 | ✓ | CMake `add_subdirectory` 或合并发行版；最低 API 级别待 PoC 确定（候选 26：AAudio 可用） |
| 静态库 `.a` / 共享库 `.so` | ✓ | arm64-v8a；x86_64 仅用于模拟器 |
| GUI 应用 | ✓ | 自研 Android 平台后端，基于 **GameActivity**（主，带 GameTextInput 输入法）或 NativeActivity（最小依赖）；处理 Surface 创建/销毁、`onPause/onResume`、配置变化、输入、窗口 insets |
| 原生 ELF 可执行文件 | △ | **无窗口**：离屏渲染到图像、布局编译、测试、基准。不得假设能获得图形窗口 |
| 嵌入现有 App | ✓ | 宿主提供 `ANativeWindow`（来自 SurfaceView/TextureView）或 GPU 设备，按 Embedded 协议驱动 |

Surface 生命周期规则：`APP_CMD_TERM_WINDOW` 时必须在回调返回前停止使用并销毁交换链（Android 会在回调返回后回收 Surface）；GPU 设备与资源保留，`APP_CMD_INIT_WINDOW` 时重建交换链。

## 7. 验收（Phase 1–2 的对应任务见任务书）

- [ ] 同一进程创建两个 `LnvContext`，各自渲染到不同窗口，互不影响（测试 `ctx_multi`）。
- [ ] 不链接 Platform/App，仅用 Core+GPU+Render2D 在 Win32+D3D11 宿主中绘制，宿主状态前后一致（测试 `embed_d3d11_state`）。
- [ ] 不链接 Platform/App，在 Vulkan 宿主中绘制，验证层零报错（测试 `embed_vulkan`）。
- [ ] 合并发行版 `ui` 配置档以 C17 与 C++17 编译并通过测试集。
- [ ] 销毁 Context 时未释放对象被逐一报告（Debug）。
- [ ] 自定义分配器统计：一帧稳态渲染中堆分配次数为 0（Render2D 路径，测试 `alloc_steady_state`）。
