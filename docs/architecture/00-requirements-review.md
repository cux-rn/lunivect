# 00 · 需求审查：矛盾、风险与修正建议

> 状态：Phase 0 草案 · 作者：Claude（首席架构师）· 2026-12-01
> 依据项目任务书 §33："如果要求存在矛盾、过度设计、技术风险、不合理性能指标或不必要的复杂度，必须主动指出。"
> 每条给出：问题 → 影响 → 建议 → 需要谁决定。**标 ⚠ 的条目需要人类负责人拍板。**

---

## A. 范围与节奏

### R-01 ⚠ 范围相当于 Qt + Godot 的子集之和
- **问题**：任务书同时要求 GUI 框架、2D/3D 渲染器、音频、媒体、游戏框架、可视化设计器、5 个平台、多语言绑定。Qt、Godot 都是十年以上、数百贡献者的项目。
- **影响**：若按模块平均推进，所有模块都会长期停留在"能演示、不能用"的状态，这恰是任务书 §06-19 禁止的。
- **建议**：定义 **Lunivect 1.0 = Core + Platform + GPU + Render2D + Text + UI + Layout + Animation + Studio MVP + Audio（基础）**，桌面三平台。Render3D/Scene3D、Media 全功能、移动端放到 1.x。路线图已按此重排（`ROADMAP.md`）。
- **决定人**：项目负责人。

### R-02 ⚠ Studio 依赖的高级控件被排在 Studio 之后
- **问题**：原路线 Phase 3 做 Studio MVP，Phase 5 才做"专业控件"。但 Studio 本身需要 TreeView、PropertyGrid、DockSpace、带高亮的源码编辑器。
- **影响**：Studio MVP 要么无法开始，要么用临时控件拼凑——违反"Studio 必须用框架自身开发"。
- **建议**：TreeView、PropertyGrid、SplitView/DockSpace（基础版）、CodeEditor（基础版：高亮、行号、诊断下划线，不含折叠/多光标）前移到 Phase 2–3。同时在 Phase 3 提供 `.lnvl` 的 **LSP 语言服务**，让早期用户在 VS Code 中获得补全与诊断，不必等 Studio 编辑器成熟。

### R-03 "Phase 8 才稳定 API/ABI、才做安全审计"太晚
- **问题**：所有模块到最后才冻结 ABI，意味着之前的绑定、示例、文档都要反复返工；安全审计放最后，解析器漏洞会被固化进格式。
- **建议**：**按模块冻结**——模块进入 `Stable` 等级时冻结其 ABI（见 `docs/api/01-c-api-conventions.md` 稳定性等级）。所有不可信输入解析器（Layout、图片、字体、音视频容器）**从第一天带 fuzz 目标**进入 CI。

---

## B. 性能指标的定义问题

### R-04 ⚠ "基础 GUI 程序 3 MB 级别"需要精确定义
- **问题**：未定义"基础程序"包含什么、是否静态链接、是否含字体。
- **粗估**（**仅为数量级估计，非实测**，PoC-5 实测后替换）：SDL3 精简静态 0.8–1.5 MB；FreeType 0.4–0.7 MB；HarfBuzz 0.6–1.2 MB；Lunivect 自身 0.5–1.0 MB；内置着色器 < 0.1 MB。合计约 2.5–4.5 MB。
- **关键冲突**：捆绑一套 CJK 字体就要 10–20 MB 量级。
- **建议**：定义 "基础 GUI 程序" = Windows x64、Release、静态链接、剥离符号、**不捆绑字体（使用系统字体）**，内容为窗口 + 文本 + Button + TextField + 滚动列表。3 MB 作为目标，PoC 实测后若超过 4 MB 需负责人重新确认指标。

### R-05 "空闲私有工作集 30 MB"受 GPU 驱动支配
- **问题**：创建 D3D/Vulkan 设备后，驱动用户态组件会在进程内分配私有内存，量级因厂商与驱动版本差异很大，框架无法控制。
- **建议**：指标拆成两项：①**框架增量** = 应用工作集 − 同环境"仅创建窗口+设备+清屏"基线程序工作集（框架可控，目标 ≤ 15 MB，待 PoC 校准）；②绝对值按 GPU 厂商分别记录、只报告不考核。

### R-06 "冷启动 150 ms"需要区分冷/热磁盘缓存与驱动着色器缓存
- **建议**：统一度量为"进程创建 → 首帧 Present 返回"，分别报告：系统重启后首次（冷）、第二次运行（热）。驱动着色器缓存状态需记录。内置着色器离线编译（见 RHI 文档），避免运行时编译。

### R-07 测试机是混合显卡笔记本，显示路径会影响延迟
- **问题**：RTX 4070 Laptop + i7-14650HX（带核显）机型通常存在 Optimus/MUX 两种显示路径。经核显输出时，独显帧需要额外拷贝，延迟和帧时间分布都不同。
- **建议**：基准报告必须记录：显示连接方式（内屏/外接）、MUX 模式（独显直连/混合）、实际渲染 GPU 与输出 GPU、刷新率、VRR 状态。见 `docs/performance/02-benchmark-spec.md`。

---

## C. 技术矛盾

### R-08 "核心 C17 + 像 ImGui 一样源码集成"与文本栈、Apple 平台的语言现实
- **事实**：HarfBuzz 是 C++（提供单文件合并源 `harfbuzz.cc`）；Metal 后端需要 Objective-C；D3D 可以用 C（`COBJMACROS`）但较繁琐。
- **影响**：只要启用完整文本系统，宿主项目就必须有 C++ 编译器；Apple 平台必须编译 `.m`。"纯 C 项目丢进两个文件即可"只对**不含复杂文本的子集**成立。
- **建议**：明确承诺：Lunivect **自有代码**是 C17（同时可作为 C++ 编译）；后端与第三方依赖按各自语言编译。源码集成发行版按"核心 C 文件 + 可选后端文件 + 依赖源码目录"组织（见 `05-context-and-embedding.md`）。

### R-09 ⚠ Hi-Fi 无损、独立变速变调、EQ/DSP 不能同时在同一信号链上成立
- **事实**：任何变速变调、EQ、音量≠1.0、重采样、抖动都会改变样本值，不再是 bit-perfect。32-bit float 能精确表示 ≤24-bit 整数 PCM，但不能精确表示 32-bit 整数 PCM；共享模式下系统混音器还可能重采样。
- **建议**：定义互斥的播放模式（`BitPerfect` / `Standard` / `Creative`），UI 必须显示当前模式及"信号链是否透明"。详见 `docs/multimedia/02-audio.md`。

### R-10 "单文件发布"与 LGPL 依赖、字体、平台框架冲突
- **事实**：FFmpeg 官方 LGPL 合规清单建议**动态链接**并提供对应源码（<https://ffmpeg.org/legal.html>）。静态链接 LGPL 库到闭源程序需提供可重链接的目标文件，实务上很少有人这样做。
- **建议**：单文件发布只承诺给不含 LGPL 组件的配置；启用 FFmpeg 后端时必须随附 DLL/SO。默认媒体解码走平台系统接口（见 R-14）。

### R-11 已核验：SDL_GPU 无法接入宿主已有的 GPU 设备
- **事实**：SDL 3.4 的 `SDL_CreateGPUDeviceWithProperties` 支持的属性只有调试、低功耗、驱动名、可选特性、着色器格式等，**没有导入外部 VkDevice/ID3D12Device/MTLDevice 的属性**；后端为 Vulkan、D3D12、Metal、WebGPU，**没有 D3D11**（<https://wiki.libsdl.org/SDL3/SDL_CreateGPUDeviceWithProperties>，<https://wiki.libsdl.org/SDL3/SDL_CreateGPUDevice>）。
- **影响**：补充要求 §5–7（Embedded 模式不接管宿主 GPU 设备）无法建立在 SDL_GPU 之上。
- **结论**：Lunivect 需要自己的 RHI，并且每个后端都要支持"导入外部设备/命令列表/渲染目标"。这不是"为了自研而自研"。

### R-12 Android：SDL3 自带 Java Activity，与"NativeActivity 等原生宿主"的要求不完全一致
- **事实**：NativeActivity 的输入法支持很弱；Google 推荐的 GameActivity（Jetpack/AGDK，集成 GameTextInput）是 NativeActivity 的直接后继（<https://developer.android.com/games/agdk/game-activity>）。
- **建议**：Android 平台后端自研，基于 **GameActivity**（主）与 NativeActivity（最小依赖备选），不使用 SDL3 的 Android 路径。桌面三平台初期使用 SDL3。
- **普通 ELF 程序**：通过 `adb shell` 运行的原生可执行文件不属于任何 Activity，**不能合法获得窗口**。支持的模式只有：无头离屏渲染（输出到图像）、布局编译、单元测试、基准测试。音频输出在 shell 进程中不作保证。

### R-13 Embedded 模式接入 D3D12/Vulkan 宿主的状态交接复杂度
- **问题**：D3D11 宿主只需保存/恢复管线状态（ImGui 的 dx11 后端就是这样做的）；D3D12/Vulkan 宿主涉及资源状态/布局、描述符堆、队列所有权、同步原语。
- **建议**：Phase 1 只承诺 D3D11 与 Vulkan 宿主嵌入；D3D12 宿主嵌入随 D3D12 后端一起交付。每个后端的嵌入"状态契约"写进 API 文档并有自动化测试。

### R-14 音视频编解码的专利风险
- **事实**：H.264、HEVC、AAC 等格式在部分司法辖区受专利池约束；FFmpeg 的 LGPL 许可不涉及专利授权。
- **建议**：Media 默认后端使用**操作系统媒体框架**（Windows Media Foundation、Apple AVFoundation/VideoToolbox、Android MediaCodec）——系统厂商处理了平台内的专利授权问题。FFmpeg 作为可选后端，由应用开发者自行承担其编解码配置的合规责任。**本条不是法律意见**，正式发布前需法律审查。

### R-15 无障碍被列为普通需求，实际是多平台大工程
- **事实**：Windows UI Automation、macOS NSAccessibility、Linux AT-SPI、Android AccessibilityNodeInfo、iOS UIAccessibility 是五套完全不同的接口。
- **建议**：Phase 2 就设计控件语义树（成本低，后补代价高）；Windows UIA 实现在 1.0 前完成；其余平台评估 AccessKit（MIT/Apache-2.0，含 Chromium 派生 BSD 代码，有 C 绑定 accesskit-c）。注意 AccessKit 是 Rust 实现，引入会带来 Rust 工具链依赖，需 ADR 决策。

### R-16 Studio "默认不执行项目代码"与"自定义控件预览"冲突
- **问题**：用户用 C 写的自定义控件要在 Studio 中预览，就必须加载执行用户代码。
- **建议**：Studio 主进程永不加载用户代码；自定义控件预览在**独立的预览宿主进程**中运行，需项目级信任确认，崩溃不影响 Studio。未信任时自定义控件显示为带名称的占位框（这是明示的降级，不是伪实现）。

---

## D. 命名与外部关系

### R-17 ⚠ 布局扩展名 `.lvl` 与游戏关卡文件冲突
- `.lvl` 被大量游戏和关卡编辑器用作关卡文件扩展名，而 Lunivect 本身面向游戏开发，同一项目中可能同时出现两种 `.lvl`。
- **建议**：改为 **`.lnvl`**（与 `lnv_` 前缀一致），二进制布局为 `.lnvlb`。冲突检索尚未执行（见 BRAND.md §9）。见 ADR-0006（Proposed）。

### R-18 "Neon" 一词多用（已解决，2026-12-01）
- 负责人澄清：Neon 是参与开发的 Gemini 模型的名字；音乐播放器已命名为 **Opus**（独立项目，当前基于 Qt6 开发，Phase 5 迁移到 Lunivect 作为验证项目）。
- 约定：代码中 `neon` 一词**只指 ARM NEON SIMD**（`LNV_HAS_NEON`）；`opus` 一词在 Lunivect 代码中**只指 Opus 音频编解码器**（libopus），播放器在 Lunivect 仓库内的文档中称"Opus 播放器"。

### R-19 osu! 导入的边界
- osu! 是 ppy Pty Ltd 的商标。导入**用户本机已有的**谱面文件可行；不得分发 osu! 的皮肤、素材、谱面；Lunivect Rhythm 的玩法、视觉与音效必须原创，不得复刻 osu!mania。谱面与歌曲版权属于原作者，应用只做本地导入，不提供下载。

---

## E. 工程流程

### R-20 "禁止 TODO 冒充实现"需要可执行的约定
- **建议**：未实现的 API 必须返回 `LNV_ERR_NOT_IMPLEMENTED` 并在 `docs/status/feature-matrix.md`（Phase 1 建立）中登记；CI 扫描 `TODO`/`FIXME` 并要求关联任务编号（`TODO(T2-UI-014)`）。任何返回"成功"但没做事的函数视为缺陷。

### R-21 多 AI 并行开发的一致性风险
- 不同 AI 的代码风格、错误处理习惯、对规范的理解会漂移。
- **建议**：`AGENTS.md` 作为强制规范；公共头文件变更必须走 RFC；每个 PR 必须由"非作者 AI"或人类审查；CI 门禁（格式、静态分析、ASan/UBSan、fuzz 冒烟、ABI 检查）是唯一真相来源。

### R-22 WASM 目标虽是远期，但现在就影响 RHI 设计
- **建议**：RHI 的**核心特性集**限制在 WebGPU 可表达的范围内（无几何着色器、无任意资源别名、显式管线状态），高级特性一律走能力查询的扩展。这样远期增加 WebGPU 后端不需要重写上层渲染器。

---

## F. 已确认不存在冲突的要求

- Retained 为主 + 即时 Canvas：同一渲染器下可共存（Canvas 是一种控件，内部直接录制 Render2D 命令）。
- 240 Hz 与"静止 CPU 接近零"：事件驱动调度可同时满足（静止时不渲染，动画时按显示器节拍渲染），见 `09-frame-scheduling.md`。
- 百万级虚拟列表：只要数据不存放在控件里、行高用前缀和结构，就是 O(可见行) 的问题。
- 不依赖 Qt/ImGui/Flutter，同时可以使用 FreeType/HarfBuzz 等专业库：与 §06-12 一致。

---

## 决策请求汇总

| 编号 | 需要决定 | 建议 |
|---|---|---|
| R-01 | 1.0 范围 | 按本文 A 节裁剪 |
| R-04 | 3 MB 指标的定义 | 按本文定义，PoC 后复核 |
| R-09 | 音频播放模式划分 | 三种互斥模式 |
| R-17 | 布局扩展名 | `.lnvl` |
| R-18 | 播放器代号 | 已解决：播放器名为 Opus；代码中 `neon` 仅指 SIMD |
| ADR-0009 | 项目许可证 | MIT（依赖审计后确认） |
| BRAND §4.2 | 两个派生色 | 接受 Vector Deep / Slate Deep |
