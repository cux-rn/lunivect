# 04 · 模块体系与依赖拓扑

> 状态：Phase 0 草案 · 2026-12-01
> 相对任务书 §08 的调整：增加 **Image**（不可信图片解码独立隔离）、**App**（Standalone 胶水层，Embedded 不需要）、**Inspect**（自动化/诊断）三个模块；"Graphics" 拆为 **GPU（RHI）/ Render2D / Render3D**；Shader Tools 归入工具链。

## 1. 依赖拓扑（正式）

```mermaid
graph BT
  core[Core]
  image[Image] --> core
  platform[Platform] --> core
  gpu[GPU / RHI] --> core
  text[Text] --> core
  text -.可选.-> image
  anim[Animation] --> core
  audio[Audio] --> core
  r2d[Render2D] --> gpu
  r2d -.可选.-> text
  ui[UI] --> r2d
  ui --> text
  ui --> anim
  layout[Layout] --> ui
  app[App] --> platform
  app --> ui
  app -.可选.-> layout
  media[Media] --> audio
  media --> gpu
  game2d[Game2D] --> r2d
  game2d --> anim
  game2d -.可选.-> audio
  r3d[Render3D] --> gpu
  scene3d[Scene3D] --> r3d
  scene3d --> anim
  inspect[Inspect] --> ui
  ext[Extensions] --> ui
  ext -.按控件.-> media
  ext -.按控件.-> scene3d
  ext -.按控件.-> audio
```

箭头表示"依赖于"。虚线为编译期可选依赖：关闭时相关功能**不存在**（编译期移除 API），而不是存在但返回假结果。

### 关键边界说明

- **GPU 不依赖 Platform**。交换链创建只需要 Core 中定义的 `LnvNativeSurface`（HWND / NSView+CAMetalLayer / ANativeWindow / wl_surface / X11 Window 的纯数据联合体）。这是 Embedded 模式的前提。
- **UI 不依赖 Platform**。UI 消费 Core 中定义的输入事件结构（`LnvEvent`），通过 `LnvUiHostServices` 回调表请求剪贴板、光标形状、输入法位置、打开 URL 等宿主服务。Standalone 时由 App 模块实现这张表，Embedded 时由宿主实现。
- **Text 不依赖 GPU**。Text 输出整形结果与 CPU 字形位图；字形图集与 GPU 上传在 Render2D 中。
- **Audio 不依赖任何图形模块**。音频线程不得间接依赖 GPU 或 UI。
- **Layout 分两层**：`layout/syntax`（词法、语法、CST/AST、诊断、二进制格式；只依赖 Core，供编译器、Studio、LSP 使用）与 `layout/runtime`（把布局实例化为 UI 树；依赖 UI）。

## 2. 模块职责

| 模块 | CMake 目标 | 职责 | 不负责 | 第三方依赖 |
|---|---|---|---|---|
| Core | `Lunivect::Core` | 基础类型、`LnvResult`、分配器、Arena/Pool、容器、UTF-8 字符串、数学、日志、文件与虚拟文件系统、线程原语、任务调度、单调时钟与时钟映射、输入事件结构、原生句柄结构、诊断 | 窗口、渲染、文本整形 | 无 |
| Image | `Lunivect::Image` | 解码/编码 PNG、JPEG、（可选）WebP/AVIF；尺寸与内存上限；色彩空间标记 | 纹理上传 | Wuffs（ADR-0011；Phase 1 只解码 PNG/JPEG，RFC-0004） |
| Platform | `Lunivect::Platform` | 窗口、显示器、DPI、输入、输入法、剪贴板、拖放、文件对话框、托盘、通知、系统主题、生命周期 | 渲染、控件 | SDL3（桌面后端）、GameActivity（Android） |
| GPU | `Lunivect::GPU` | RHI：设备、交换链、缓冲、纹理、采样器、着色器、管线、命令缓冲、渲染通道、同步、能力查询、外部资源导入、设备丢失 | 场景、2D 图元 | volk、VMA（Vulkan）；D3D12MA（若启用 D3D12） |
| Text | `Lunivect::Text` | 字体加载与回退、整形、双向、断字/断行、字素簇、段落排版、命中测试、光标/选择几何、字形光栅化 | GPU 图集 | FreeType、HarfBuzz、SheenBidi、libunibreak（ADR-0005）；可选依赖 Image 模块，用来解码位图彩色字形（ADR-0005 决策 14） |
| Render2D | `Lunivect::Render2D` | 2D 图元、路径、渐变、阴影、裁剪/遮罩、图层、批处理、字形图集、自定义着色器、离屏 | 控件语义 | 无（可选 libtess2 用于复杂路径三角化，PoC 定） |
| Animation | `Lunivect::Animation` | 缓动、关键帧、时间线、Storyboard、属性动画驱动（与 UI 解耦的数值动画） | 时钟源本身（在 Core） | 无 |
| UI | `Lunivect::UI` | 控件树、属性系统、样式与主题、布局引擎、事件传播、焦点、命中测试、滚动、虚拟化、无障碍语义树、基础控件 | 窗口创建、文件解析 | 无 |
| Layout | `Lunivect::Layout` | `.lnvl` 语言：syntax 层 + runtime 层；二进制布局；热重载协议 | 执行脚本 | 无 |
| App | `Lunivect::App` | Standalone 胶水：`lnv_app_*`、`lnv_window_*`、主循环、帧调度、把 Platform 事件接入 UI、交换链管理 | 任何 Embedded 场景 | — |
| Audio | `Lunivect::Audio` | 设备、流、混音、重采样、DSP 图、FFT、音频时钟、设备切换/断开恢复、独占模式 | 解码视频 | miniaudio（后端）、Signalsmith Stretch（变速变调，可选） |
| Media | `Lunivect::Media` | 解封装/解码接口、播放器、音画同步、Seek、字幕、视频纹理、硬件解码 | 编码、流媒体协议（1.0） | 平台媒体框架；FFmpeg（可选，动态链接） |
| Game2D | `Lunivect::Game2D` | 精灵、场景、Camera2D、TileMap、粒子、碰撞、固定步长循环、输入状态 | 物理引擎（可选扩展） | 无 |
| Render3D | `Lunivect::Render3D` | 网格、材质、相机、光照、阴影、PBR、实例化、后处理 | 编辑器 | cgltf（导入器在工具或扩展中） |
| Scene3D | `Lunivect::Scene3D` | 场景树、变换层级、骨骼动画、glTF 场景实例化 | 物理 | — |
| Inspect | `Lunivect::Inspect` | 控件树导出、布局边界、截图、合法交互注入、溢出检测、性能计数器；可选本地 IPC | 远程网络访问 | 无 |
| Extensions | `Lunivect::Ext::<Name>` | `ModelImport`（glTF、OBJ）；`Svg`（把 `.svg` 读成可绘制数据，RFC-0056）；`Viewport3D`（放一个 `Scene3D` 场景的控件，RFC-0024 §5）；1.0 之后按需要再加。十六进制、代码编辑、终端、时间轴这类专业控件由软件用 `RFC-0043` 自己写 | — | 按扩展 |

工具（不进入运行时）：`lunivect`（CLI）、`layoutc`、`shaderc`、Studio、`lnvl-ls`（语言服务器）、`amalgamate`。

## 3. 最小组合（补充要求 §14 的验证）

| 用法 | 需要的模块 | 不需要 |
|---|---|---|
| 只用 2D 渲染器嵌入游戏 | Core + GPU + Render2D | Platform、Text、UI、App |
| 带文本的 2D 叠加层 | 上 + Text | Platform、UI、App |
| 嵌入 UI 到现有程序 | Core + GPU + Render2D + Text + Animation + UI（+ Layout） | Platform、App |
| 完整独立应用 | 上 + Platform + App | — |
| 布局编译器/LSP | Core + Layout(syntax) | 全部图形模块 |
| 纯音频应用（无界面） | Core + Audio | 全部图形模块 |

每种组合在 CI 中都有一个独立编译 + 运行的目标（`tests/configs/`），防止依赖悄悄蔓延。

## 4. 接口分级

| 级别 | 位置 | 规则 |
|---|---|---|
| 公共 API | `include/lunivect/<module>.h` | C17，`lnv_`/`Lnv`/`LNV_` 前缀；稳定性等级标注（Experimental / Stable / Deprecated） |
| 后端 SPI | `include/lunivect/backend/*.h` | 供第三方写平台/GPU/音频后端；版本号独立，变化需 RFC |
| 模块内部 | `src/<module>/*.h` | 不安装，不对外；其他模块**不得**包含 |

模块之间只能通过公共 API 或后端 SPI 交互。CI 中的 include 检查脚本会拒绝 `src/ui/` 包含 `src/render2d/` 内部头文件之类的越界。

## 5. 编译期开关

```
LNV_ENABLE_IMAGE / PLATFORM / GPU / TEXT / RENDER2D / ANIMATION / UI / LAYOUT / APP
LNV_ENABLE_AUDIO / MEDIA / GAME2D / RENDER3D / SCENE3D / INSPECT
LNV_GPU_D3D11 / LNV_GPU_D3D12 / LNV_GPU_VULKAN / LNV_GPU_METAL
LNV_PLATFORM_SDL3 / LNV_PLATFORM_WIN32 / LNV_PLATFORM_ANDROID / LNV_PLATFORM_HOST
LNV_MEDIA_PLATFORM / LNV_MEDIA_FFMPEG
LNV_TEXT_COMPLEX (默认 ON；OFF 时不链接 HarfBuzz/SheenBidi，见 Text 文档 §7)
```

依赖关系由构建系统检查：打开 `LNV_ENABLE_UI` 而关闭 `LNV_ENABLE_TEXT` 会在配置阶段报错，而不是在链接阶段才失败。

## 6. 禁止事项

- 循环依赖（CI 用依赖图检查脚本验证）。
- 模块间共享可变全局状态。
- 为"以后可能用到"而增加的依赖边——新增依赖边需要 ADR。
- 在 Core 中放入任何需要第三方库的功能。
