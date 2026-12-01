# 02 · 现有框架调研与功能矩阵

> 状态：Phase 0 草案 · 2026-12-01
> 说明：版本号与许可证为 2026-12-01 核验值（GitHub API / 官方页面 / 许可证原文），来源见文末。功能矩阵中的判断基于公开文档，**未做实测**；"△"表示有但受限。

## 1. 调研对象与借鉴点

| 项目 | 语言 / 许可 | 架构要点 | Lunivect 借鉴 | Lunivect 不采用 |
|---|---|---|---|---|
| **Qt 6** | C++ / LGPLv3、GPL、商业 | 模块化（Core/Gui/Widgets/Quick）；QRhi 抽象 D3D11/D3D12/Vulkan/Metal/OpenGL；Qt Quick 在 Windows **默认 D3D11**、macOS 默认 Metal | 模块边界、QRhi 的"现代 API 子集"抽象层级、Windows 默认 D3D11 的取舍 | 体积、元对象编译器（moc）、许可复杂度 |
| **Dear ImGui** | C++ / MIT | 即时模式；平台后端 + 渲染后端分离，源码直接编入宿主；后端覆盖 DX11/DX12/Metal/Vulkan/WebGPU/SDL_GPU | 源码集成方式、"后端文件"组织、宿主拥有一切资源 | 即时模式作为唯一模型；无复杂文本整形；无无障碍 |
| **SDL3** | C / zlib | 平台抽象（窗口、输入、音频、托盘、文件对话框）+ SDL_GPU（Vulkan/D3D12/Metal/WebGPU） | 初期桌面平台后端 | SDL_GPU 作为 RHI（无法导入宿主设备，无 D3D11，见 R-11） |
| **raylib** | C / zlib | 极简 C API、单一全局状态 | API 易用性、示例驱动文档 | 全局单例、OpenGL 依赖 |
| **sokol** | C / zlib | 单头文件、生成式句柄（index+generation）、零初始化描述结构 | 句柄设计、`desc` 结构 + 默认值约定 | 头文件即实现的组织方式（大型框架难维护） |
| **Flutter** | Dart+C++ / BSD-3 | 自绘渲染（Impeller）、保留式控件树、热重载 | 自绘带来的视觉自由、状态保持的热重载 | Dart 运行时、AOT 工具链体积 |
| **Godot 4** | C++ / MIT | 编辑器与运行时同源；RenderingDevice 抽象 Vulkan/D3D12/Metal；场景树 | 编辑器用引擎自身构建（"吃自己的狗粮"） | 引擎级规模 |
| **Slint** | Rust（含 C++ API）/ GPLv3、免版税（不含嵌入式）、商业 | 声明式 `.slint` 语言、实时预览、可编译为原生代码、面向嵌入式 | DSL + 编译器 + LSP + 预览的整体链路 | Rust 工具链要求；许可对嵌入式场景收费 |
| **LVGL** | C / MIT | 嵌入式 GUI，`lv_` 前缀 | 资源受限下的控件设计 | — （命名避让 `lv_`） |
| **AndLua / AndLua+** | Lua / — | Lua Table 声明布局、可视化布局助手 | 布局语法的直观性、"设计器 ↔ 布局表"体验 | 运行时执行 Lua 才能加载布局 |
| **Clay** | C / zlib | 单头文件 Flex 式布局库，极快 | 布局算法的数据导向实现思路 | 直接依赖（布局是 Lunivect 自研核心） |
| **ThorVG** | C++ / MIT | 轻量矢量渲染（SVG/Lottie） | 未来 SVG/Lottie 支持的候选依赖 | 作为 Render2D 核心（需要 GPU 批处理一体化） |
| **Electron / Tauri** | JS/Rust | WebView/Chromium 渲染 UI | —（反面基准：体积、内存、启动） | 全部 |

## 2. 功能矩阵

| 能力 | Qt 6 | ImGui | SDL3 | raylib | Flutter | Godot | Slint | **Lunivect 目标** |
|---|---|---|---|---|---|---|---|---|
| C ABI | ✗ | △（cimgui） | ✓ | ✓ | ✗ | △（GDExtension） | △ | ✓ |
| 源码直接集成 | ✗ | ✓ | △ | ✓ | ✗ | ✗ | ✗ | ✓ |
| 嵌入宿主窗口/设备 | △ | ✓ | ✗ | ✗ | △ | ✗ | △ | ✓ |
| 保留式控件 | ✓ | ✗ | ✗ | ✗ | ✓ | ✓ | ✓ | ✓ |
| 即时绘制 Canvas | ✓ | ✓ | ✗ | ✓ | ✓ | ✓ | △ | ✓ |
| 声明式布局语言 | QML | ✗ | ✗ | ✗ | Dart 代码 | .tscn | .slint | `.lnvl` |
| 可视化设计器 | ✓ | 第三方 | ✗ | 第三方 | 第三方 | ✓ | △（预览/编辑器插件） | Studio |
| 复杂文本整形/双向 | ✓ | ✗ | ✗ | ✗ | ✓ | ✓ | ✓ | ✓ |
| 输入法 | ✓ | △ | ✓ | △ | ✓ | ✓ | ✓ | ✓ |
| 无障碍 | ✓ | ✗ | ✗ | ✗ | ✓ | △ | ✓ | 1.0：Windows |
| 音频 | ✓ | ✗ | ✓ | ✓ | 插件 | ✓ | ✗ | ✓ |
| 统一音画时钟 | ✗ | ✗ | ✗ | ✗ | ✗ | △ | ✗ | ✓ |
| 视频播放 | ✓ | ✗ | ✗ | ✗ | 插件 | △ | ✗ | 1.x |
| 3D 视口作为控件 | ✓ | ✓（手工） | ✗ | ✗ | 插件 | ✓ | △ | 1.x |
| 模块编译期裁剪 | △ | — | ✓ | △ | ✗ | △ | △ | ✓ |
| 无托管运行时/GC | ✓ | ✓ | ✓ | ✓ | ✗ | ✓ | ✓ | ✓ |

## 3. 对 Lunivect 的结论

1. **没有现成方案同时满足"保留式 + C ABI + 可嵌入 + 完整文本 + 多媒体时钟"**，这是 Lunivect 存在的理由。
2. **最接近的竞品是 Slint**（DSL + 编译器 + 预览 + 原生）。差异必须清楚：Lunivect 是 C ABI、源码可集成、宽松许可（暂定 MIT）、多媒体与游戏一等公民。文档中不贬低竞品。
3. **ImGui 的后端组织方式已被大量项目验证**，Lunivect 的嵌入设计直接沿用"核心 + 平台后端 + 渲染后端"三段式，但渲染后端之上多一层 Lunivect RHI，使 Render2D/Render3D 只写一次。
4. **Qt 在 Windows 默认 D3D11** 支持了 Lunivect 首个 Windows 后端选择 D3D11 的判断（稳定性、视频互操作、嵌入宿主最常见），见 `docs/rendering/01-rhi.md`。

## 4. 来源

- Qt Quick 默认图形 API："The defaults are currently Direct3D 11 for Windows, Metal for macOS, OpenGL elsewhere." <https://doc.qt.io/qt-6/qtquick-visualcanvas-scenegraph-renderer.html>
- Dear ImGui 后端列表：<https://github.com/ocornut/imgui/blob/master/docs/BACKENDS.md>
- SDL3 GPU 驱动名（vulkan/direct3d12/metal/webgpu）：<https://wiki.libsdl.org/SDL3/SDL_CreateGPUDevice>；最新版本 release-3.4.20（2026-11-03）
- Slint 许可：<https://github.com/slint-ui/slint/blob/master/LICENSE.md>
- Clay（zlib）：<https://github.com/nicbarker/clay>；ThorVG（MIT）：<https://github.com/thorvg/thorvg>；LVGL（MIT）：<https://github.com/lvgl/lvgl>
- sokol（zlib）：<https://github.com/floooh/sokol>
