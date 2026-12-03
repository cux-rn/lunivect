# Phase 0b PoC：哪些已由 Phase 1 正式实现回答，哪些交接

> 2026-12-04 · Claude。负责人 2026-12-03 的决定："已被正式实现回答的 PoC，由 Claude 补记结论并更新 ADR；文本栈、布局语言、彩色 Emoji、音频等后续阶段的 PoC 交接给其他 AI。"
> 规则：只写测过的事实，并指向测试、报告或 PR；没有测的写明没有测。计划原文：`01-poc-plan.md`。

## 总表

| PoC | 状态 | 依据 | 相关 ADR |
|---|---|---|---|
| PoC-1 工具链基线 | **已回答** | CI 每次提交 C17 与 C++17 双编译（MSVC 19.52、clang-cl、gcc、clang、NDK r30 clang）；Android ELF 在小米 14 Pro 上运行（T1-AND-01，PR #11） | ADR-0002 补记 |
| PoC-2 图形后端与着色器链路 | **部分回答** | D3D11、Vulkan 后端（PR #4、#8、#12），共用渲染测试与 Golden；FXC/DXC/SPIRV-Cross 链路（PR #5、#6）。**未做**：D3D12 对比、PresentMon 显示延迟、非 NVIDIA 设备 | ADR-0003 → Accepted |
| PoC-3 SDL3 vs Win32 | **部分回答** | SDL3 后端与一致性测试（PR #14、#15），Windows 模态循环实时调整尺寸（PR #16）。**未做**：真实输入法、自定义标题栏与贴靠布局、时间戳精度对比、每显示器 DPI 切换的人工验收 | ADR-0004 保持 Proposed |
| PoC-4 嵌入状态契约 | **已回答** | `gpu.d3d11.embed_state`（宿主管线状态前后零差异）、`gpu.vulkan.embed_vulkan`（验证层零消息）、示例 embed-d3d11 / embed-vulkan（PR #16）。**未做**：`ASSUME_DIRTY` 的开销测量 | ADR-0003 |
| PoC-5 体积与内存基线 | **部分回答** | 基准报告（下节）：hello-quad 对"窗口 + 设备 + 清屏"基线程序的 B-SIZE、B-MEM、B-START；体积与内存增量在预算内，热启动超出（KI-030）。**未做**：文本栈（FreeType、HarfBuzz）还没入库，按依赖归因的体积（需要链接映射解析） | 01-budget §3 仍是估计 |
| PoC-6 帧调度 | **部分回答** | App 空闲时不唤醒（`conformance.app.idle_sleeps`：500 ms 内 1 次唤醒，即退出）；B-IDLE 的 CPU%。**未做**：ETW 系统级唤醒、两个不同刷新率窗口同时动画、真实拖动 | — |
| PoC-I 图片解码 | **已回答** | 37 个文件对比，JPEG 只有 Wuffs 与 libjpeg-turbo 逐像素一致；fuzz 发现并修复一处未写像素问题（PR #17） | ADR-0011 |
| PoC-7 Android | **部分回答** | 无头 ELF 用 Vulkan 离屏渲染 Golden 场景并在真机上与 lavapipe 参考图一致（T1-AND-01）。**未做**：GameActivity、交换链生命周期、GameTextInput | — |
| PoC-T1 文本栈 | 交接 | — | ADR-0005 |
| PoC-L 布局解析器 | 交接 | — | ADR-0006 |
| PoC-T2 彩色 Emoji | 交接 | — | ADR-0005 |
| PoC-A 音频、PoC-8 音游链路、PoC-9 媒体 | 交接 | — | ADR-0008 |

## PoC-1 工具链基线

- C17 与 C++17：
  - 自有代码全部以 C17 编译；
  - C++17 编译覆盖公共头文件（`cpp.headers`）、全部模块合成一个翻译单元（`tests/cpp/all_unity.cpp`，同时检查跨模块的 static 名字不冲突），以及合并发行版的 C++17 编译（`lnv_amal_cpp`，PR #18）。
- 编译器：MSVC 19.52（GitHub Windows runner）与 19.44（开发机）、clang-cl、Linux gcc 与 clang（含 ASan/UBSan、TSan）、NDK r30 clang。
- 原子操作用自己的 `lunivect/core/atomic.h`，不依赖 MSVC 的 `<stdatomic.h>`。最低 MSVC 声明为已测试的 19.44（ADR-0002）。
- NDK r30：配置时检查版本（`cmake/LunivectAndroid.cmake`）；`.so`、`.a` 与 ELF 测试程序经 `tools/android/adb_run.py` 在真机运行。

## PoC-2 图形后端

- 两个首批后端都已实现，抽象没有偏向 D3D11：同一组渲染测试（`gpu.d3d11.*`、`gpu.vulkan.*`）与 7 个 Golden 场景，两个后端结果一致。
- 着色器链路：一个 HLSL 源经 FXC 生成 DXBC、DXC 生成 SPIR-V、SPIRV-Cross 生成 MSL；生成物入库，CI 重新生成比对，SPIR-V 经 spirv-val，MSL 经 Metal 编译器。Slang 没有评估。
- 计划中的帧时间、显示延迟与 D3D12 对比没有做：开发机账户没有管理员权限，PresentMon 无法采集（KI-029）；也没有非 NVIDIA 设备。ADR-0003 的推翻条件因此没有被检验，留到 D3D12 决策前（Phase 6）。

## PoC-4 嵌入

- **D3D11**：宿主设置非默认状态后，Lunivect 在其设备上绘制；测试逐项读取宿主管线状态（渲染目标、视口、裁剪、光栅化、混合、着色器、常量缓冲、资源、采样器、拓扑、顶点与索引缓冲），前后零差异。设备被真实移除后由宿主恢复（`gpu.d3d11.embed_removed`，D3D11On12）。
- **Vulkan**：Lunivect 录制到宿主的命令缓冲，宿主提交并报告完成；开验证层（含同步验证）零消息，在 lavapipe 与 RTX 4070 上都通过。
- `LNV_GPU_IMPORT_ASSUME_DIRTY`（跳过状态保存与恢复）已实现，但计划中的开销对比没有测。

## PoC-5 体积与内存（以 BENCH-01 报告为准）

报告：`reports/2026-12-03-phase1-nvidia-geforce-rtx-4070-laptop-gpu-154df96b17d9.{json,md}`（开发机，RTX 4070 Laptop，MSVC 19.44 Release，提交 154df96，静态链接，未开 LTO；D3D11，FIFO，640×480 DIP 窗口）。基线程序是 `benchmarks/baseline-d3d11`（Win32 + D3D11 + 清屏，不含 Lunivect）。

| 项 | hello-quad | 基线 | 预算（01-budget §2） |
|---|---|---|---|
| 可执行文件体积 | 1 688 064 字节（`.text` 1.28 MB） | 14 336 字节 | ≤ 3 MB：**符合**（但还没有 Text、Render2D） |
| 空闲私有工作集（中位数，60 个样本） | 14.79 MiB | 10.41 MiB | 框架增量 4.38 MiB，预算 ≤ 15 MB：**符合** |
| 热启动（中位数，20 次） | 488.6 ms（95% CI 483.9–492.7） | 374.5 ms（95% CI 369.2–378.3） | ≤ 150 ms：**不符合**，基线本身就超出（KI-030） |
| 空闲 CPU（60 s） | 单核 0.10% | 单核 0.03% | — |
| 连续渲染帧间隔（3×60 s，24 747 个） | 中位数 6.06 ms（165 Hz），P99 6.18 ms，超过中位数 1.5 倍的 0 个 | — | — |

结论：
- 体积与内存在当前模块下都在预算内。01-budget §3 的按依赖分配仍是估计：报告没有按模块归因（需要链接映射解析），文本栈也还没入库。
- 热启动不符合预算，而且不含 Lunivect 的基线也不符合，所以这项预算在这台机器上需要先弄清基线的时间花在哪里（KI-030）。
- 未测量（原因写在报告里，KI-029）：冷启动、显存、GPU 时间、PresentMon 上屏时刻、ETW 系统唤醒、非 NVIDIA 设备、Linux。

## 交接给后续开发者的 PoC

- **PoC-3 剩余部分**：真实输入法、自定义标题栏与 Windows 11 贴靠布局、输入时间戳精度。它们决定 ADR-0004 是否增加 Win32 原生后端（KI-025、KI-026）。
- **PoC-T1、PoC-T2**：文本栈与彩色 Emoji，Text 模块开工前。文本栈依赖（FreeType、HarfBuzz、SheenBidi、libunibreak）的下载需要负责人确认（DECISIONS 2026-12-03）。
- **PoC-L**：Layout 解析器。
- **PoC-6 剩余部分**：需要 ETW（管理员）与多刷新率显示器。
- **PoC-7 剩余部分**：GameActivity 后端（Phase 2）。
- **PoC-A、PoC-8、PoC-9**：Phase 4–5。
