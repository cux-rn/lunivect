# 功能状态矩阵

> 规则：只使用 `not started` / `in progress` / `implemented (untested on X)` / `done (CI)` / `blocked (原因)` / `not planned (1.0)`。
> 代码中返回 `LNV_ERR_NOT_IMPLEMENTED` 的函数必须在文末“未实现登记”表中有一行，`tools/checks/check_repo.py` 第 9 项核对（T1-DOC-01）。

更新：2026-12-10（Phase 3 核心开发与 PR #121 收尾均已合并至 `main`；PR #122 已审查通过并打 `merge-on-green` 待合并；人工/硬件验收项标为 `blocked (待负责人验收)`）。
- **done (CI)**：在 CI 的 Windows x64（MSVC Debug/Release/ASan、clang-cl）、Linux x64（gcc Release、clang Debug 含 X11/Wayland、ASan+UBSan、TSan）、macOS（`macos-clang-debug`，Metal）与 Android arm64 交叉编译配置中通过。
- **本机**：Windows 11 x64，MSVC 19.44 与 clang-cl 21 的四种配置。
- **Android 真机**：小米 14 Pro（SM8650、Adreno 750、Vulkan 1.3、Android 16），NDK r30 构建，在开发机上用 `ctest --preset android-arm64-*` 运行。
- **Android 设备测试不在 CI 运行**（KNOWN_ISSUES KI-010）；macOS CI 运行于 `Apple Paravirtual device`（未在真机 Apple Silicon / Intel Mac 测试）。

| 模块 | 功能 | 状态 | 计划阶段 |
|---|---|---|---|
| Core | 基础类型、`LnvResult`、断言/panic、版本信息 | done (CI) | 1 |
| Core | 原子操作（GCC/Clang 内建 + MSVC Interlocked） | done (CI, x64)；implemented (untested on ARM64) | 1 |
| Core | 分配器接口、默认分配器、跟踪分配器（泄漏报告、故障注入） | done (CI) | 1 |
| Core | Arena、Pool、生成式句柄表 | done (CI) | 1 |
| Core | Vec、HashMap(u64)、SPSC 环、MPMC 有界队列 | done (CI)（含 TSan 多线程压力） | 1 |
| Core | 字符串视图/缓冲、UTF-8/UTF-16、哈希、字符串驻留 | done (CI)（含 libFuzzer 冒烟） | 1 |
| Core | 数学（向量/矩阵/四元数/矩形/颜色、sRGB） | done (CI) | 1 |
| Core | 2D 矢量路径数据与校验（`lunivect/core/path.h`、`lnv_path_validate`，RFC-0007 §7） | done（PR #57，CI） | 2 |
| Core | 数学 SIMD 版本（SSE2/NEON）：`lnv_mat4_mul`、`lnv_mat4_transform`；标量版本保留为基准 | done（PR #13，CI）：`math.simd_matches_scalar`：2000 组随机矩阵，SIMD 与标量都与双精度参考相差不超过 8ε·Σ\|项\|，单位矩阵逐位相等，NaN 传播一致。x64 SSE2 全部逐位相同；NEON 只在本机小米 14 Pro 上测（约 59% 逐位相同，其余在容差内，标量代码被编译成 FMA） | 1 |
| Core | 结构化日志（接收器、级别过滤） | done (CI) | 1 |
| Core | 实时线程事件环 `LnvLogRing`（无格式化、溢出计数、非实时线程刷出） | done (CI) | 1 |
| Core | 诊断计数器 `lnv_diag_*`（按名注册、实时安全更新、快照） | done (CI) | 1 |
| Core | 对象调试名 | not started（随 GPU-01 资源与 UI 节点实现；Core 不单独提供） | 1–2 |
| Core | 线程、互斥、条件变量、once | done (CI)；implemented (untested on macOS) | 1 |
| Core | 信号量、CPU 核数查询 | done (CI)；implemented (untested on macOS) | 1 |
| Core | 线程优先级提示（Windows 含 MMCSS、Linux nice/SCHED_FIFO、Android nice） | done (CI, Windows/Linux)；Android：`core.thread` 在真机上通过（本机，不在 CI）；Apple 平台返回 `LNV_ERR_UNSUPPORTED`，not started | 1 |
| Core | 任务执行器：`LnvJobExecutor` 接口、工作线程池、内联执行器、`lnv_job_parallel_for`、Context 集成 | done (CI)（含 TSan、100 万任务压测）；工作窃取 not started（TECH_DEBT TD-005） | 1 |
| Core | 单调时钟、`LnvClockMap`（稳健拟合、预热、限速修正） | done (CI) | 1 |
| Core | 路径规范化、原生/目录文件系统、`lnv_fs_read_all` | done (CI) | 1 |
| Core | 文件内存映射与 `LnvFileView` | done (CI) | 1 |
| Core | `res://` 目录文件系统大小写严格（Windows：最终路径比对） | done (CI)（Windows NTFS；Linux 本来区分大小写）；macOS（APFS 默认不区分大小写）not started | 1 |
| Core | `LnvContext`（注入、线程归属、每线程错误、泄漏报告、描述结构按 `size` 演进、任务执行器、`lnv_context_next_id` 每上下文原子递增编号） | done（PR #1、#2、#67，CI） | 1 / 2 |
| Core | 原生窗口描述 `LnvNativeSurface`（Win32/Cocoa/UIKit/Android/Wayland/Xlib/XCB，纯数据） | done (CI) | 1 |
| Core | 输入事件结构 `LnvEvent`（`lunivect/core/event.h`，RFC-0002）：键盘（USB HID 键码方案）、文本与组合、鼠标/触摸/笔统一指针、窗口、拖放、文件对话框结果、用户事件 | done（PR #15，CI） | 1 |
| Image | PNG/JPEG 解码（RFC-0004，Wuffs，ADR-0011）：格式检测、只读文件头、RGBA8 输出（16 位取高字节、灰度与调色板展开、隔行）、直通/预乘 alpha、先比较上限再分配（宽、高、像素数、解码器工作内存）、溢出检查、未写像素不带出旧内存；任意线程 | done（PR #17，CI：`image.decode` 16 个文件与参考解码器 Pillow（zlib、libjpeg-turbo）逐像素一致；`fuzz_image_png`/`fuzz_image_jpeg` 冒烟与 ASan/UBSan、TSan 构建通过；本机另跑过 libFuzzer 共 170 万次） | 1 |
| Image | 颜色管理（ICC、gAMA、cHRM）、WebP/AVIF/GIF、编码 | not started | 2+ |
| Platform | 公共层（RFC-0002）：事件队列与字符串生命周期、窗口表、`lnv_platform_wake`（任意线程）、参数校验 | done（PR #15，CI：`platform.host`；本机另在 Android 真机上通过） | 1 |
| Platform | host 后端（嵌入）：包装宿主窗口，宿主推送事件，剪贴板/光标/输入法位置经回调交给宿主 | done（同上） | 1 |
| Platform | SDL3 后端：窗口（创建/销毁/显示/尺寸/全屏/DPI/内容缩放）、事件转换（时间戳映射到 `lnv_time_now_ns`）、文本输入与组合、剪贴板文本、拖放、光标、文件对话框（异步）、显示器、系统主题、原生句柄 | done（PR #15，CI：`conformance.platform` 在 Windows 与 Linux 的 Xvfb（X11）、weston headless（Wayland）上通过，平台窗口上 D3D11/Vulkan 交换链呈现，Wayland 的剪贴板因无 seat 跳过；本机另核对 150% 缩放下 DIP/像素换算）。文件对话框只测了参数校验（交互式，KI-025）；真实输入法只经注入事件测试（PoC-3） | 1 |
| Platform | 实时调整尺寸回调 `lnv_platform_set_live_resize_callback`（RFC-0003）：Windows 模态尺寸调整循环里由 SDL 的事件监视回调触发，回调内 poll 不再抽取、wait 不等待 | implemented（`conformance.platform.live_resize` 注入 SDL 的模态循环 expose；本机 Windows；**真实拖动只能人工验收**，KI-026） | 1 |
| Platform | macOS（SDL3 + Metal 视图） | done（PR #41，CI：`conformance.platform` 在 macOS `macos-26-arm64` 上通过，含 `SDL_Metal_CreateView`、Cocoa 窗口/DPI/剪贴板/事件/注入式实时调整尺寸与 Metal 交换链呈现；真机 Apple Silicon / Intel Mac 与真实拖拽缩放未测） | 2 |
| Platform | Android（GameActivity） | not started | 2（PoC）/ 7 |
| Platform | Win32 原生后端 | not started（视 PoC-3） | 1–3 |
| GPU | RHI 公共层 T1-GPU-01：`gpu.h` Phase 1 子集、后端 SPI、句柄表、描述与录制校验、帧编号与完成跟踪（后端或宿主上报）、延迟销毁、帧环形上传、回读、交换链语义、设备丢失状态、调试名、泄漏报告、诊断计数器 | done (CI)（CPU 测试后端） | 1 |
| GPU | D3D11 后端 T1-GPU-02：设备创建（硬件/WARP，硬件不可用时回退 WARP）、缓冲/纹理/采样器/DXBC 着色器/管线/渲染通道、上传（含常量缓冲 D3D11.1 偏移）、回读、event query 帧完成、DXGI flip-discard 交换链（等待对象、sRGB 视图、调整尺寸、最小化）、调试名、设备移除检测 | done (CI, WARP)；本机另在 NVIDIA RTX 4070 Laptop 上通过（调试层零警告） | 1 |
| GPU | D3D11 导入宿主设备（Embedded）与宿主管线状态保存/恢复 | done (CI)（`gpu.d3d11.embed_state`） | 1 |
| GPU | D3D11：低功耗适配器选择、`IMMEDIATE`（tearing）与 `FIFO` 呈现模式 | implemented (untested)：测试只用了 `MAILBOX` 与默认适配器 | 1 |
| GPU | D3D11 导入宿主纹理（`lnv_gpu_texture_import_d3d11`，RFC-0001） | done（PR #12，CI）：`gpu.d3d11.texture_import` 在 WARP 上把宿主纹理当渲染目标和采样源、核对像素与错误情况 | 1 |
| GPU | 帧节拍等待 `lnv_gpu_swapchain_wait`（RFC-0003）：帧外等交换链名额，D3D11 用帧延迟可等待对象，Vulkan 用 `VK_KHR_present_wait`（设备没有时立即返回），Metal 在属主线程按在途呈现命令缓冲节拍（`caps.present_wait = false`） | done（PR #16、#41，CI：公共层规则 `gpu.frames`；`gpu.d3d11.swapchain`（WARP）、`gpu.vulkan.swapchain`（lavapipe）与 `gpu.metal.swapchain`（macOS）每帧前等待；本机另在 RTX 4070 上开验证层） | 1 |
| GPU | Vulkan 后端 T1-GPU-03：实例/设备创建（硬件优先，`SOFTWARE` 选 lavapipe）、VMA 内存、缓冲/纹理/采样器/SPIR-V 着色器/管线、动态渲染、每帧描述符池、按 mip 跟踪布局与批量屏障、上传与回读、每帧 fence、调试名、验证层与同步验证 | done（PR #8，CI）：Linux 与 Windows 上在 lavapipe 运行，Linux 普通构建开验证层（含同步验证）、sanitizer 构建不开；Golden 7 个场景与 D3D11 一致。本机另在 RTX 4070 上开验证层通过；Android 小米 14 Pro（Adreno 750）上离屏渲染测试与 Golden 通过（T1-AND-01，不开验证层，不在 CI） | 1 |
| GPU | Vulkan 交换链：Win32 surface、MAILBOX/IMMEDIATE 不可用时退回 FIFO、`present_wait`、尺寸跟随 surface、最小化 | Win32：done（PR #8，CI：Windows 上的 lavapipe；本机另在 RTX 4070 上测试）；Xlib、Wayland、Android surface implemented (untested)，XCB not started（KI-021） | 1 |
| GPU | Vulkan 嵌入：导入宿主设备、录制到宿主命令缓冲、宿主报告完成、导入宿主图像（`lnv_gpu_texture_import_vulkan`） | done（PR #8，CI：`gpu.vulkan.embed_vulkan`，Linux 上开验证层零消息） | 1 |
| GPU | Vulkan 设备丢失后重建 | done（PR #29，CI）：`gpu.vulkan.recover` 在 Windows 与 Linux 的 lavapipe 上通过（Linux sanitizer 构建不开验证层）；交换链恢复由 `conformance.app.device_loss` 在 Linux 的 Xvfb（X11）与 weston（Wayland）上覆盖，Win32 surface 上的交换链恢复没有单独测试；Android 未测；导入的设备返回 `LNV_ERR_UNSUPPORTED` | 2 |
| GPU | Vulkan 1.1/1.2 设备（`VK_KHR_dynamic_rendering` 路径） | implemented (untested)：测试设备都是 1.3 以上（KI-021） | 1 |
| GPU | 设备丢失后重建（RFC-0001）：公共层保存描述与着色器字节码，恢复后句柄不变、对象按描述重建、`lnv_gpu_device_generation` 通知内容所有者重新上传；独立设备 `lnv_gpu_device_recover`，嵌入设备 `lnv_gpu_device_lost` + `lnv_gpu_device_restore_d3d11`；`lnv_gpu_device_simulate_loss` 供测试 | done（PR #12，CI）：公共层 `gpu.frames.device_recovery`；D3D11 `gpu.d3d11.recover`（WARP，调试层零消息）与 `gpu.d3d11.embed_removed`（D3D11On12 上用 `ID3D12Device5::RemoveDevice` 真实移除后由宿主恢复）；本机另在 Android 真机上跑公共层。缓冲与纹理内容不恢复（设计如此） | 1 |
| GPU | 着色器工具 `tools/shaderc`：HLSL → DXBC（fxc）、DXBC 反射（RDEF/ISGN）→ 带 `slot` 的绑定声明、`TEXCOORD<location>` 规则、确定性生成头文件、Windows CI 重新生成比对 | done（PR #5，CI） | 1 |
| GPU | 着色器工具：SPIR-V 1.3（DXC 1.9.2609）与 MSL 2.1（SPIRV-Cross）输出；编译器版本锁定与安装脚本 `fetch_toolchain.py`；DXC 与 FXC 寄存器互相核对；改写 set/binding；cbuffer 偏移、顶点输入位置号、跨阶段位置号检查 | done（PR #6、#8、#40，CI）：Windows 重新生成并比对；Linux 上 `spirv-val` 校验并在 Vulkan 驱动（lavapipe、本机 RTX 4070）运行；macOS CI 上编译并在 Metal 设备（`Apple Paravirtual device`，`MTL_DEBUG_LAYER=1`）运行全部渲染与 Golden 场景（KI-019 已关闭） | 1 / 2 |
| GPU | Golden 测试框架 T1-GPU-05：离屏渲染 → 回读 → 按 ±2/255、≤0.1% 规则比较 → 失败时输出实际图与差异图（CI 上传）；参考图按后端存放；更新脚本 | done（PR #5，CI：Windows 4 种配置在 WARP 上通过） | 1 |
| GPU | 2D 纹理数组（RFC-0005）：`LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY`、按层初始上传/`texture_update`/`copy_texture_to_buffer`、`LNV_GPU_BINDING_TEXTURE_ARRAY`、设备丢失重建、`tools/shaderc` 反射 `Texture2DArray` | done（PR #34、#40，CI：Windows WARP/lavapipe、Linux lavapipe、macOS Metal；`gpu.validate`、`gpu.{d3d11,vulkan,metal}.texture_array` 与 `golden.{d3d11,vulkan,metal}.texture_array`；本机 RTX 4070 通过（Claude 复核）；Android 未测；`2D_ARRAY` 带 `RENDER_TARGET` 返回 `LNV_ERR_NOT_IMPLEMENTED`） | 2 |
| GPU | GPU 计时与时间戳查询（RFC-0005）：`lnv_gpu_set_timing`、作用域标记、`lnv_gpu_frame_timing`、历史环形缓冲、空帧返回 0 ns、稳态零堆分配、D3D11（disjoint + timestamp）与 Vulkan（QueryPool，含嵌入模式）、设备丢失后重建 | done（PR #35，CI：Windows WARP/lavapipe、Linux lavapipe；公共层 `gpu.frames.timing` / `gpu.frames.timing_steady_state_no_alloc`、D3D11 `gpu.d3d11.timing`、Vulkan `gpu.vulkan.timing` 与嵌入模式 `gpu.vulkan.embed_vulkan`；本机 RTX 4070 通过（Claude 复核）；Android 与 Metal 未测） | 2 |
| GPU | Metal 后端 T2-MTL-01（独立核心渲染）：Objective-C + MRC（ADR-0012）、设备创建（`SOFTWARE` 返回 `UNSUPPORTED`）、缓冲/纹理（含 2D 数组）/采样器/MSL 2.1 着色器/管线/渲染通道、上传与回读、调试名、每帧命令缓冲完成跟踪、`device_release`/`device_recreate` | done（PR #40，CI：macOS `macos-clang-debug` 在 `Apple Paravirtual device` 开 `MTL_DEBUG_LAYER=1` 通过 `gpu.metal.*`、`amal.gpu.metal.*` 与 8 个 `golden.metal.*` 场景，未开 `MTL_SHADER_VALIDATION=1` 见 KI-039；未在真机 Apple Silicon、Intel Mac、iOS 上测试） | 2 |
| GPU | Metal 交换链与帧节拍（`LNV_NATIVE_SURFACE_COCOA`）：`NSView`（需主线程，按 `backingScaleFactor` 维护 `contentsScale`，无 AppKit 链接依赖）或宿主传入 `CAMetalLayer`（可跨线程）、`BGRA8_UNORM`/`BGRA8_UNORM_SRGB`/`RGBA16_FLOAT`、`FIFO`/`IMMEDIATE`（不支持 `MAILBOX`）、`swapchain_wait` 属主线程在途呈现节拍、尺寸调整/0×0 最小化/设备丢失重建 | done（PR #41，CI：macOS `macos-clang-debug` 开 `MTL_DEBUG_LAYER=1` 通过 `gpu.metal.swapchain`、`gpu.metal.swapchain_off_main_thread`、`amal.gpu.metal`、`conformance.platform`、`conformance.app` 与 `example.hello_quad`；未在真机 Apple Silicon、Intel Mac、iOS 上测试） | 2 |
| GPU | Metal 嵌入与原生访问（`include/lunivect/gpu_metal.h`，RFC-0006）：纯 C17/C++17（无 Apple 系统头、`void *` 原生对象）、导入宿主 `MTLDevice`（`retain`，不建队列/不提交/不等待、禁用交换链）、录制进宿主 `MTLCommandBuffer`（支持帧内切换）、`device_lost` + `restore_metal`、导入宿主 `MTLTexture`（独立与嵌入均支持，空闲链表复用包装结构实现稳态每帧零堆分配）、原生对象访问 | done（PR #42，CI：macOS `macos-clang-debug` 开 `MTL_DEBUG_LAYER=1` 通过 `gpu.metal.{native_access,embed,texture_import_errors,embed_zero_alloc,embed_restore}` 与 `amal.gpu.metal`，`cpp.headers` 在 Windows/Linux/Android/macOS 验证纯 C++17 编译；未在真机 Apple Silicon、Intel Mac、iOS 上测试） | 2 |
| GPU | Metal GPU 计时（RFC-0005） | not started（KI-038：T2-MTL-01 计时 SPI 留 NULL，所有 Metal 设备报告 `timestamp_queries = false`，无可用设备验证 `MTLCounterSampleBuffer`） | 2 |
| GPU | D3D12 | not started（待定） | 6 |
| Render2D | 图元、渐变（O(1) 哈希索引色带缓存）、盒阴影、状态栈、剪刀与单层解析裁剪、像素对齐、A8/RGBA8 纹理数组图集（RFC-0009 帧完成精确回收）、图片/九宫格/`draw_texture`、批处理与统计、多 DPI Golden 与 §11 基准（T2-R2D-01，RFC-0007） | done（PR #49、#50、#52，CI：D3D11 WARP、Vulkan lavapipe、macOS Metal 三后端 1.0/1.25/1.5/2.0 Golden 全部 0 像素超 2/255，最大差 2/255；硬件 D3D11/Vulkan 在 RTX 4070 上验证；§11 基准对比：批次 10 达到 ≤ 30 目标，CPU 合计 P50 1.006 ms 略超 ≤ 1.0 ms 目标（+0.6%），且系 i7-14650HX 上用 A8 四边形代替真实字形的结果，R2 级设备与真实文字只会更慢，优化留到 T2-BENCH-02；未在 Android 实机上运行） | 2 |
| Render2D | 嵌套圆角/旋转裁剪遮罩层、`push_layer`/`pop` 透明度与混合图层、尺寸分桶离屏纹理池（连续 180 帧空闲回收）、任意纹理离屏渲染、矢量路径填充/描边（自适应展平 + 带孔桥接 + Morton z-order 空间索引剪耳三角化 + 居中 ±0.5 px AA 边缘带；折线 `MITER`/`BEVEL` 走路径描边；`> 1e7` 坐标拒画并报 `LIMIT_EXCEEDED`）、R8 路径裁剪遮罩与 `fuzz_r2d_path`、自定义片段着色器（`include/lunivect/shaders/render2d_custom.hlsli` + `tools/shaderc` `render2d_custom` 模式；画布打开时拒绝 `shader_destroy`）与 `r2d_v2` 四 DPI 多后端 Golden（T2-R2D-02，RFC-0007 §3、§6、§7） | done（PR #60、#61、#62、#63，CI：D3D11 WARP、Vulkan lavapipe、macOS Metal 三后端 `r2d_v2` 四 DPI Golden 一致；硬件 RTX 4070 D3D11/Vulkan 32 项全部通过；Release 路径基准见 `reports/2026-12-06-render2d-nvidia-geforce-rtx-4070-laptop-gpu-0a7e6ebd7f78.md`；未在 Android 实机上运行。**已知限制**：① 嵌套圆角/旋转裁剪内部重叠的 `SCREEN`/`MULTIPLY` 图元结果与不嵌套时不同（KI-042；R8 路径裁剪不受影响）；② 自交多边形的 `NONZERO`/`EVEN_ODD` 精确填充语义留到 Phase 3，Phase 2 保证不崩溃、无翻转三角形且结果确定；同向部分重叠子路径按独立外轮廓绘制，半透明颜色下重叠区会叠加两次） | 2 |
| Render2D | 字形绘制（`lunivect/render2d_text.h`：`lnv_canvas_draw_text_layout`、`lnv_canvas_draw_glyph_run`）、A8 图集页软上限按页 LRU 淘汰与整页批量上传、1/4 px 亚像素与 1.5× 提示阈值、`SOLID`/`THICK`/`DOTTED` 装饰线、`> 96` 物理像素矢量轮廓路径 + 256 槽 / 8 MiB LRU 三角化缓存（含坏轮廓空白缓存）、DirectWrite 校准文本 gamma/对比度曲线、字形统计（`glyph_cache_hits`/`glyph_cache_misses`/`glyph_paths`）与 `r2d_text` 多语言四 DPI Golden（T2-R2D-03，RFC-0007 §9、RFC-0008 §8） | done（PR #67、#72，CI：Windows 4 配置、Linux 4 配置、macOS Metal 与 Android arm64 构建通过；硬件 RTX 4070 D3D11/Vulkan 通过；三后端 `r2d_text_{100,125,150,200}` 通过（WARP vs lavapipe 最大差 2–3/255，超 2/255 像素 0–2 个）；DirectWrite 灰度对比度校准报告见 `docs/rendering/r2d-text-comparison.md`；128 px 文本行三角化基准见 `reports/2026-12-06-render2d-nvidia-geforce-rtx-4070-laptop-gpu-5fc93f40bcba.md`；未在 Android 实机上运行。**已知限制**：旋转/斜切下字形按位图变换采样不重新光栅化） | 2 |
| Render2D | 彩色字形绘制（`RGBA8` 图集页半配额软上限按页 LRU 与双向图片回收、超满页跳过不出错且每帧最多一次告警、`USES_FOREGROUND` 两步缓存键、仅调制 alpha 不染 RGB 且跳过对比度曲线、`> 512 px` 双线性放大、坏字形回退灰度/空白与每面单次告警、`r2d_color_text` 四 DPI Golden，T2-TEXT-02 PR 2，RFC-0008 §8） | done（PR #71、#72，CI：Windows 4 配置、Linux 4 配置、macOS Metal 与 Android arm64 构建通过；硬件 RTX 4070 D3D11/Vulkan 验证层 `render2d.*`（36/36）与单帧 200/400 个 128 px `seguiemj.ttf` Emoji 探针通过；三后端 `r2d_color_text_{100,125,150,200}` 通过（WARP vs lavapipe 最大差 `2/255`、超 `2/255` 像素数为 `0`）；未在 Android 实机上运行） | 2 |
| Text | 文本引擎、不可变引用计数 `LnvFontCollection`、字体发现/回退与缓存（Windows DirectWrite + 汉字分流 + SA 脚本断行；Linux fontconfig；macOS/Android 占位待对应平台文本任务）、字体匹配/可变字体实例化/合体标记、字体度量（`hhea`/`OS/2 USE_TYPO_METRICS`）、纯文本 UAX #29 字素簇与词边界（T2-TEXT-01 PR 1，PR #53，RFC-0008） | done（PR #53，CI：Windows 4 配置、Linux 4 配置含 fontconfig/ASan 零泄漏/TSan 零竞态、`macos-clang-debug`、`Android arm64` `shared.exports` 通过；macOS Core Text 与 Android `AFontMatcher` 留待各自平台文本任务；Linux 无系统 SA 脚本词级断行器，按 ADR-0005 决策 7 退回字素簇折行） | 2 |
| Text | 段落排版流水线 ①–⑧（SheenBidi UAX #9 双向与 L1–L2 重排、脚本分段、逐字素簇回退、HarfBuzz `hb-ot` 整形与 4 MiB LRU 整形缓存、libunibreak UAX #14 normal/strict + Windows DirectWrite SA 断行、RFC-0008 §4 行高与对齐、截断与省略号、装饰线合并、并发排版，T2-TEXT-01 PR 2，RFC-0008） | done（PR #54，CI 12/12 绿待审合并：含 `linux-clang-tsan` 8 线程并发排版逐字形位一致、`linux-clang-asan`、`shared.exports`；Unicode 17.0.0 官方核对见 `docs/text/unicode-conformance.md`：GraphemeBreakTest 正反向 766/766 100.00%、LineBreakTest normal 19 196/19 338 99.27%、strict 19 338/19 338 100.00%） | 2 |
| Text | 命中测试、光标（含双向主/次光标、软换行亲和、`GDEF` LigCaretList / 字素簇等分连字光标、非字素簇边界吸附）、选区矩形（含双向不连续多矩形）、视觉/逻辑移动（T2-TEXT-01 PR 3，RFC-0008 §6） | done（PR #56，CI 12/12 绿待审合并） | 2 |
| Text | FreeType 属主线程灰度光栅化（1/4 px 亚像素、`NONE`/`LIGHT` 提示、合体粗体/斜体、`> 512 px` 超限保护）、`FT_Outline_Decompose` y 向下矢量轮廓（`LnvPathData`）、`lnv_text_layout_engine`/`lnv_text_engine_context` 与上下文唯一 `lnv_font_face_id`、`fuzz_font` 与 `fuzz_text_layout`（T2-TEXT-01 PR 4 + T2-R2D-03，RFC-0008 §7–§8） | done（PR #57、#58、#67，CI） | 2 |
| Text | 彩色字形（`LNV_GLYPH_RASTER_COLOR`、`lnv_font_face_has_color`、COLRv1 全节点/28 合成模式/3 渐变×3 延伸/Var 节点/ClipBox 与防环超限保护、> 4 MiB 临时缓冲自动释放、COLRv0、CBDT/sbix 经 HarfBuzz 子字体 + 可选 `Lunivect::Image`、UTS #51 Emoji 呈现方式与系统 Emoji 字体、字体面引擎归属校验，T2-TEXT-02 PR 1，RFC-0008 §4/§7） | done（PR #70、#71、#72，CI：Windows 4 配置含 ASan、Linux 4 配置含 ASan/TSan、macOS、Android arm64 构建、`LNV_ENABLE_IMAGE=OFF`、`LNV_BUILD_SHARED=ON`、`fuzz_font` 与 `seguiemj.ttf` 51 字形全过；Release 实测 32 px 0.148 ms/字形、128 px 1.284 ms/字形，见 `reports/2026-12-07-text-colrv1-bench.md`；未在 Android 实机上运行） | 2 |
| Text | 竖排、断字、Ruby、SVG-in-OT | not planned (1.0) | — |
| UI | 核心与基础控件 | done（PR #83–#94，CI：节点树、8 层属性与动画层、主题样式缓存、两遍布局、事件/焦点/命令/手势、绑定/弹出层/语义树与 14 个 Phase 2 基础控件） | 2 |
| UI | Phase 3 扩展控件：`ListView`（`LnvListModel`）、`SplitView`（`LNV_WIDGETS_EXTENDED`、`LNV_POPUP_SCRIM`） | done（PR #107，CI；100 万行等高/变高虚拟化与 `B-LIST-1M`、三后端 Golden 通过；`SplitView` 分隔条虚拟语义子节点 `LNV_ROLE_SPLITTER` 留 Phase 4，见 KI-050） | 3 |
| UI | Phase 3 扩展控件：`Menu`/`ContextMenu`、`Dialog`、`TabView` 与 Gallery 页 | done（PR #110，CI；级联子菜单、模态焦点陷阱、非模态 Esc 关闭、TabView 与三后端 Golden 通过；逐页签语义节点留 Phase 4） | 3 |
| UI | 无障碍（Windows UIA） | implemented（PR #150、#152 与 #156，RFC-0017：完整 11 项 UIA 控件模式、虚拟子节点 `SplitView` 分隔条/`TabView` 页签、`ListView` `SizeOfSet`/`PositionInSet`、增量语义事件与 `NODE_DESTROYED` 按节点断开、`ITextProvider`/`ITextRangeProvider` `Character`/`Word`/`Document` 文本单位（密码字段将 `Word`/`Line`/`Paragraph` 视作 `Document` 避免暴露明文结构）、`FindText`（正向/反向/ASCII 大小写折叠；密码字段返回 `NULL`）、`GetAttributeValue`/`FindAttribute` 支持 `IsReadOnly`（不支持属性返回 `UiaGetReservedNotSupportedValue` / `E_NOTIMPL`）、150% DPI 往返与全 Gallery `IUIAutomation` 客户端自动化测试；`ITextRangeProvider` 的 `Line`/`Paragraph` 单位、`GetBoundingRectangles`、`RangeFromPoint` 及除 `IsReadOnly` 外的富文本属性返回 `E_NOTIMPL` 留 Phase 5；NVDA 人工听读待负责人） | 4 |
| Layout | 词法、语法、无损 Green-Red CST、增量解析、格式化与 `specs/layout.ebnf` v1.0 Normative（`Lunivect::LayoutSyntax`，Core-only，T3-LAY-01，RFC-0015） | done（PR #116，CI；`layout.syntax` 333 正例 + 320+ 负例 + 120 步增量等价 + 格式化幂等 + 60 步 OOM 零泄漏、`fuzz_layout_syntax` 与 CI Lua 5.4/5.5.1 `load()` 校验） | 3 |
| Layout | 语义分析、20 种类型/7 内建/绑定字节码编译器与静态验证器、`.lnvlb` v1 二进制编码/不可信解码（`specs/lnvlb-format.md`）、`layoutc` CLI 与 `schemas/layout.schema.json`（Core-only，T3-LAY-02，RFC-0015） | done（PR #118、#121，CI；全 `LNVL3xxx`–`6xxx` 正反例、14 函数绑定与跨平台 `fmt` `%.14g` 指数规整、`.lnvlb` 往返与安全拒载、`layout.cli.layoutc`、`fuzz_layout_bind`、KI-053 10k 行解析 16.87 ms ≤ 20 ms 与 `$ref` schema；v1 限制：单条模型路径最多一个动态下标） | 3 |
| Layout | 运行时加载器（`include/lunivect/layout.h`）、差量热重载与绑定求值器（T3-LAY-03） | done（PR #119，CI；`Lunivect::Layout`、`ui.h` 路径查找/命名处理器与 `LnvStore` `[index]` 路径及 `[` 边界通知、14 函数有界 VM 稳态 0 堆分配、`Repeat`/`when`/`Component`/`Theme`、差量热重载保留 `TextField`/`ScrollView`/焦点及 OOM 多文档保活零 UAF 收敛、`.lnvl == .lnvlb` 离屏逐像素一致、1000 节点 `.lnvlb` Release 实测 1.62–1.65 ms、`examples/layout-demo/` 与 `fuzz_layout_binary`） | 3 |
| Layout | 语言服务器 `lnvl-ls`（LSP，T4-LSP-01，ADR-0017） | implemented (untested on Linux/macOS；PR #139 + PR 2/2：`tools/lnvl-ls/` 独立零图形 stdio JSON-RPC 2.0、`utf-8`/`utf-16` 位置协商、精确 `int64` `id`、增量诊断/QuickFix/格式化/补全/悬停/跳转定义/重命名/语义高亮/颜色装饰、`layout.lsp`、`layout.lsp.e2e` 与 `fuzz_lnvl_lsp`；`B-LSP-INC` ≤ 20 ms 归 `T4-BENCH-04`) | 4 |
| App | `lnv_app_*`/`lnv_window_*`（RFC-0003）：平台 + 一个 GPU 设备、每窗口交换链、09 §2 的单线程循环（帧外等名额 → 采样输入 → 逐窗口渲染）、`ON_DEMAND`/`CONTINUOUS` 与回调请求的动画帧、空闲时无超时睡眠、交换链跟随像素尺寸、回调中销毁窗口、关闭/退出的默认处理、任意线程 `lnv_app_quit`/`lnv_app_wake` | done（PR #16、#41，CI：`app.args`；`conformance.app` 8 项在 Windows、Linux 的 Xvfb/weston 与 macOS（Metal）上通过；本机 Windows 空闲 500 ms 只唤醒 1 次（退出）、0 帧） | 1 |
| App | 实时调整尺寸时渲染（Windows 模态循环） | implemented（`conformance.app.live_resize` 注入事件；真实拖动人工验收，KI-026） | 1 |
| App | 设备丢失自动恢复（RFC-0001）：`LNV_EVENT_GPU_DEVICE_LOST` → 恢复（驱动重置中每 250 ms 重试）→ `_RESTORED`；后端不能恢复时 run/poll 返回 `LNV_ERR_DEVICE_LOST` | done（PR #16、#29、#41，CI：`conformance.app.device_loss`：D3D11/WARP、Linux 上的 Vulkan/lavapipe 与 macOS 上的 Metal 都自动恢复并继续出帧） | 1 |
| App | 帧统计（09 §10）：环形缓冲（默认 10 000 帧）、CSV 导出；等待结束、事件采样、录制、提交、present 返回、预测呈现时间 | done（PR #16、#41，CI：`conformance.app.frame_stats` 在 Windows、Linux 与 macOS 上通过） | 1 |
| App | 帧统计中的 GPU 时间 `gpu_time_ns`（RFC-0005）：支持时间戳查询的设备上自动打开计时，在 `begin_frame` 后回填已完成帧的 `gpu_ns` 并导出 CSV `gpu_time_ns` 列 | done（PR #35，CI：`conformance.app.frame_stats` 在 Windows WARP 与 Linux Xvfb/weston（lavapipe）上通过；本机 RTX 4070 通过（Claude 复核）；Android 与 Metal 未测） | 2 |
| App | 帧统计中的实际呈现时间、draw call/三角形/上传字节数 | not started（需要呈现统计与计数器接入） | 2 |
| App | 预测呈现时间的平台来源（DXGI 呈现统计、CADisplayLink、Choreographer）与滑动中位数（09 §4） | not started：Phase 1 用帧开始时刻 + 主显示器刷新周期（KI-027） | 2 |
| App | Android（GameActivity 后端） | not started：`lnv_app_create` 在没有窗口后端的平台返回 `LNV_ERR_UNSUPPORTED` | 2 |
| 示例与验证应用 | `examples/hello-quad`、`examples/embed-d3d11`、`examples/embed-vulkan`、`examples/hello-ui`、`examples/embed-ui`、`examples/layout-demo` | done（PR #16、#41、#89、#119，CI：`example.*` 在 Windows/Linux/macOS 通过） | 1–3 |
| 示例与验证应用 | `apps/gallery`（Gallery v1） | done（PR #95、#107、#110，CI）；30 分钟交互体验验收 `blocked (待负责人验收)` | 2–3 |
| 示例与验证应用 | `apps/player-demo`（2 万首合成曲库、波形/FFT、`BITPERFECT`/DSP/信号链、`.lnvl`/`.lnvlb` 与三后端 Golden，T3-VAL-01） | done（PR #120，CI）；体验验收与 Opus 迁移 `blocked (待负责人验收)` | 3 |
| Animation | 缓动函数（9 预设、CSS 三次贝塞尔、4 种阶跃）、闭式解析弹簧（欠/临界/过阻尼、重设目标 C0/C1 连续）、类型化值与三色域预乘颜色插值（默认 OKLab / sRGB / 线性 sRGB）、`LnvTransform2D`、关键帧轨道、多时钟驱动器（按时钟活跃查询、`DELAYED` 截止时刻、`ABSOLUTE_CLOCK`、减少动画偏好、稳态零堆分配，T2-ANIM-01，RFC-0010） | done（PR #64、#68、#72，CI：Windows 4 配置、Linux 4 配置含 ASan/TSan、macOS、Android `shared.exports` 通过） | 2 |
| Animation | 时间线（Storyboard 多轨道编排、`LnvStoryboardBuilder`/`LnvStoryboard`/`LnvTimeline`、外部时钟同步、跨槽同目标仲裁、循环合并与最新 256 标记截断，T4-ANIM-02，RFC-0016） | implemented (untested on Linux/macOS/Android; Windows MSVC Release/ASan & Clang Debug 14/14 PASS) | 4 |
| Audio | 核心引擎、设备管理、四种播放模式、`BITPERFECT` 整数直通、内容时钟与离线测试后端（T3-AUD-01，RFC-0012、ADR-0013、ADR-0016） | done（PR #114，CI：离线后端与 `miniaudio 0.11.26`、`SpeexDSP 1.2.1` Q8 重采样、`BITPERFECT` 协商单测、S16/S24/S32 逐样本直通、变速时钟误差 < 10 ms、100 次热插拔零泄漏、`audio.rt_probe` 实时零分配）；硬件 `BITPERFECT` 回采 `blocked (待负责人验收)` | 3 |
| Audio | DSP 节点（级联双二阶 EQ、前视砖墙限幅器、Signalsmith Stretch 独立变速变调）、KISS FFT 频谱抽头、波形峰值金字塔与自研 BPM 检测（T3-AUD-02，RFC-0012 §5.4–5.5、ADR-0014） | done（PR #115，CI：5 类双二阶 EQ、O(1) 单调队列限幅器、Signalsmith Stretch 1.4.0、KISS FFT 131.2.0、流式波形金字塔与 BPM 检测）；变速变调盲听 `blocked (待负责人验收)` | 3 |
| Audio | Android `BITPERFECT`（API 34+ Java `AudioMixerAttributes`，仅限 USB 设备） | not started（Phase 3 Android 上 `LNV_AUDIO_MODE_BITPERFECT` 返回 `LNV_ERR_UNSUPPORTED`，因 AAudio 独占不等于 bit-perfect；RFC-0012 §3.2） | 4+ |
| Media | 音频解码（Layer 1–3：`dr_libs`、`xiph`、平台框架）、自研只读元数据解析器与 `LnvMediaAudioFeeder` 供流桥接（T3-MED-01，RFC-0013、ADR-0015） | done（PR #117，CI：Layer 1 WAV/RF64/FLAC/MP3、Layer 2 Ogg Opus/Vorbis 仅解码器、`MEDIA=ON + AUDIO=OFF` 独立构建、Layer 3 Win MF 延迟加载每入口 MTA/macOS AudioToolbox/Android 探测、自研 ID3v2/v1/FLAC/Ogg/MP4 元数据、异步零 IO Seek + 无缝 `take_finished`、9 个 libFuzzer 与三桌面 `MEDIA=OFF` 零链接门禁） | 3 |
| Media | 视频解码、GPU 零拷贝视频帧、`LnvMediaPlayer`、字幕与 `VideoView`（T4-MED-02/03/04，RFC-0019、ADR-0008） | done (CI)（Windows MF+D3D11 零拷贝与 `dav1d 1.5.5` PR #153/#154/#155、SRT/WebVTT 字幕与 `VideoView` PR #157/#158/#161、macOS AVFoundation+VideoToolbox+`CVMetalTextureCache` 零拷贝与软解回退、Linux `dav1d` 基线与三后端 BT.709/BT.601 离屏 Golden、Android `AMediaCodec`+`AHardwareBuffer` Vulkan 平面导入交叉编译与 `shared.exports`、三桌面 `LNV_ENABLE_MEDIA=OFF` 零链接与 `ON --expect-present` 反证守卫；Android/macOS 真机硬件解码标 `manual`） | 4 |
| Media | 可选动态 FFmpeg 后端（Layer 4、`LNV_MEDIA_FFMPEG` 默认 `OFF`，ADR-0008 / ADR-0015） | 60/58 done (CI)；59/57、61/59 implemented (untested)（视频路径已实现运行时 `dlopen` / `LoadLibraryExW`（`LOAD_LIBRARY_SEARCH_APPLICATION_DIR \| LOAD_LIBRARY_SEARCH_SYSTEM32`）加载 `libavcodec`+`libavutil` 59/57、60/58、61/59 主 ABI 校验，零静态链接、零分发二进制；未开启或缺少共享库时优雅返回 `LNV_ERR_UNSUPPORTED`；Linux 桌面 AAC/ALAC 音频扩展留 Phase 5） | 4–5 |
| Game2D | 全部 | not started | 4 |
| Render3D / Scene3D | 全部 | not started | 6 |
| Inspect | 全部 | not started | 4+ |
| Studio | 独立项目（Layout v1 冻结后按独立计划开工） | not started | 独立 |
| 工具 | 合并发行版生成器 `tools/amalgamate`（T1-AMAL-01）：配置档 `core`、`render2d`（Core + GPU），`lunivect.h`/`lunivect.c`/`lunivect_config.h`、每个 GPU 后端一个文件（`d3d11.c`/`vulkan.c`/`metal.m` 与 `lunivect_gpu_{d3d11,vulkan,metal}.h`）、第三方依赖与声明、可复现 | done（PR #18、#40、#42，CI：`amal.*` 在 Windows（MSVC、clang-cl）、Linux（gcc、clang、ASan/UBSan、TSan）与 macOS（clang）上通过：Core 13 组、GPU validate/frames 与 D3D11/Vulkan/Metal（含嵌入接口）渲染、可复现；C 源码 C17 与 C++17 双编译） | 1 |
| 工具 | 合并发行版的 `ui`、`full` 配置档 | not started | 4+ |
| 工具 | 元数据生成管线 `tools/metagen`（控件表、Schema、文档、`SKILL.md`/`llms.txt`）、`tools/layoutc` CLI（`check`/`build`/`fmt`）与 `tools/lnvl-ls` LSP | `metagen`（PR #81/#96）、`layoutc`（PR #118）done（CI）；`lnvl-ls` `implemented (untested on Linux/macOS)`；`lunivect` CLI `not started` | 2–4 |
| 工具 | 仓库守卫 `tools/checks/check_repo.py`：编码/行尾、越界 include、poc 隔离、公共头不含 OS 头、TODO 编号、SPDX | done (CI) | 1 |
| 工具 | 仓库守卫：模块依赖图（`modules.json` 无环；源码/公共头/CMake 链接只用已声明依赖）、生成物一致性框架、每项检查的违规自测 | done (CI) | 1 |
| 工具 | 仓库守卫第 9 项：`LNV_ERR_NOT_IMPLEMENTED` 登记与代码一致（`tools/checks/not_implemented.py`，未登记或过期的行都让 CI 失败） | done（PR #19，CI：Repository checks 运行第 9 项与 3 项自测） | 1 |
| 文档 | API 参考 `docs/api/reference/`：由 `tools/docs/api_reference.py` 从公共头文件生成（函数、类型、常量与其注释），生成物入库并由仓库守卫核对 | done（PR #19，CI：仓库守卫核对生成物是最新的） | 1 |
| 工具 | 第三方依赖 `tools/deps/deps.py`：`third_party/MANIFEST.json`、目录哈希校验（CI）、按锁定提交导入、`THIRD_PARTY_NOTICES.txt` 生成；已入库 Vulkan-Headers、volk、VMA，冒烟测试 `deps.vulkan` | done（PR #7，CI；自测 12 项）。文本栈 FreeType、HarfBuzz、SheenBidi、libunibreak 与冒烟测试 `deps.text`：done（PR #25，CI） | 1 |
| 工具 | 基准框架 `tools/bench/bench.py`（T1-BENCH-01、T2-BENCH-02、T3-VAL-01）：环境采集（含 Linux 采集与虚拟显示适配器匿名化）、B-SIZE/B-START/B-MEM/B-IDLE/B-FRAMES/B-R2D-UI/B-LIST-1M/B-LAYOUT-PARSE/B-AUDIO-DSP、GPU 时间与 DXGI 显存、统计与 bootstrap 置信区间、JSON（Schema 校验）/Markdown/CSV 输出；Windows/Linux 基线程序 | done（PR #21、#76、#99、#120，CI 跑自测；R1 实机报告已入库 `reports/`）；R2 参考设备核对 `blocked (待负责人验收)`（RK-04） | 1–3 |
| 工具 | 基准：PresentMon 上屏时刻、ETW 系统唤醒与 GPU 活动、冷启动、按模块的体积归因 | not started / 需要管理员权限（KI-029） | 1–4 |
| 工具 | 图标导出 `tools/brand/export.py`（T1-BRAND-01，BRAND.md §6）：resvg 0.50.0 光栅化，Windows `.ico`、macOS `.iconset`、Android mipmap 与商店图、Linux hicolor、Web 图标；尺寸、文件集合与 SHA-256 校验 | done（PR #20，CI：Windows win-msvc-release 任务用同一个 Windows 版 resvg 生成 57 个文件，尺寸与 SHA-256 都与 `icons.sha256` 一致；本机 Pillow 能解出每个 ICO 条目；Linux 版 0.50.0 需要 glibc 2.43，没有在 Linux 上导出过） | 1 |
| 工具 | 图标：macOS 分层 `.icon`、Android 自适应图层与 VectorDrawable、MSIX 资源；Linux app-id | not started（app-id 待域名核验，KI-001） | 2+ |
| 依赖 | SDL3 3.4.22（`third_party/SDL3`，静态库，只开视频与对话框；Android/iOS 不构建），冒烟测试 `deps.sdl3`：版本、事件循环、视频驱动列表（Windows `windows`，Linux 必须同时有 `x11` 与 `wayland`） | done（PR #14，随 PR #15 合并，CI：Windows `windows`，Linux `x11` 与 `wayland`） | 1 |
| 构建 | CMake + 预设、安装导出、C++17 双编译检查、CI 工作流 | done (CI) | 1 |
| 构建 | 单个动态库 `Lunivect::Lunivect`（`LNV_BUILD_SHARED`：Core + GPU，只导出 `LNV_API` 函数；模块库仍是静态库） | done（PR #11，CI）：`shared.exports` 在 Linux 与 Android 构建上核对导出与 `LNV_API` 声明一一对应；`shared.golden.*` 在 Windows（D3D11/WARP、Vulkan/lavapipe）与 Linux 上通过，本机另在小米 14 Pro 上通过 | 1 |
| 构建 | Android arm64 预设（NDK r30，API 26）与 CI 交叉编译任务；配置时检查 NDK 版本 | done (CI, NDK r30 交叉编译) | 1 |
| 构建 | Android 设备上的测试：`ctest --preset android-arm64-*` 经 `tools/android/adb_run.py` 在连接的设备上运行全部测试，Golden 参考图推送、输出拉回 | done（PR #11；运行器自测在 CI）。设备测试本身在本机运行：小米 14 Pro 上 Release 24/24、Debug 22/22，Golden 7 个场景与 lavapipe 参考图相比 0 个超差像素，最大差 1/255。设备测试不在 CI（KI-010）；MuMu 模拟器的结果只作参考（KI-023） | 1 |
| 绑定 | C++/Rust/Zig/Python/Lua | not started | 8 |

## 未实现登记（`LNV_ERR_NOT_IMPLEMENTED`）

AGENTS §2.1：未完成的功能返回 `LNV_ERR_NOT_IMPLEMENTED` 并在此登记。`tools/checks/check_repo.py`（第 9 项，`tools/checks/not_implemented.py`）核对：`src/` 中每个产生这个结果的函数（比较除外）在下表第一列有一行，表里的函数也确实还会产生它；不一致时 CI 失败。内部函数（名字以 `_` 结尾）注明它所在的公共函数。

| 函数 | 何时返回 | 计划阶段 |
|---|---|---|
| `lnv_gpu_device_create` | `LNV_GPU_BACKEND_AUTO`，但这次构建没有编入任何 GPU 后端（例如关闭全部内置后端时的构建） | 2 |
| `lnv_gpu_device_create_builtin_` | `lnv_gpu_device_create` 内部：请求的后端没有实现或没有编入（D3D12 或未编入的后端） | 2 / 6 |
| `lnv_gpu_device_rebuild_` | `lnv_gpu_device_recover` 内部：后端未实现 `device_release`/`device_recreate`（例如自定义后端或未来尚未支持重建的新后端；D3D11、Vulkan、Metal 独立设备均已实现） | 2 |
| `lnv_gpu_buffer_create` | `LNV_GPU_BUFFER_STORAGE`、`LNV_GPU_BUFFER_INDIRECT` 用途 | 6 |
| `lnv_gpu_texture_create` | 多重采样纹理；`LNV_GPU_TEXTURE_STORAGE`、`LNV_GPU_TEXTURE_DEPTH_STENCIL` 用途；`2D_ARRAY` 带 `LNV_GPU_TEXTURE_RENDER_TARGET` 用途（RFC-0005） | 2 / 6 |
| `lnv_gpu_pipeline_create` | 多重采样管线（`sample_count` ≠ 1） | 2 |
