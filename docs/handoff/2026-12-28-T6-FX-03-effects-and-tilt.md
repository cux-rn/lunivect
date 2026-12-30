# 交接：第 23 批 · 自己写的滤镜、二十种效果、倾斜的卡片、倒影

- 日期：2026-12-28
- 分支：`claude/T6-FX-03-effects`（Claude 写）
- 状态：`implemented (untested on macOS, Android, iOS)`
- 设计：`RFC-0052`、`RFC-0053`

## 1. 做了什么

| 任务 | 内容 | 在哪里 |
|---|---|---|
| `T6-FX-03`、`T6-FX-04b` | 应用用 `.hlsl` 写自己的滤镜，`tools/shaderc --render2d-filter` 编译 | `src/render2d/filter_custom.c`、`include/lunivect/shaders/render2d_filter.hlsli` |
| `T6-FX-03`、`T6-FX-04b` | 二十种现成的效果，叫到哪个链接哪个 | `src/render2d/effects/`、`include/lunivect/render2d_effects.h` |
| `T6-FX-03` | 蒙版、Photoshop 和 Figma 的图层样式、常见的光效：用已有的拼，不加接口 | `docs/guides/02-render2d-and-text.md` §2.7 |
| `T6-FX-04b` | 倾斜和弯曲的图层 | `src/render2d/warp.c` |
| `T6-FX-08` | 控件 `TiltView`：随鼠标倾斜、翻面、封面流 | `src/ui/widgets/widget_tilt_view.c` |
| `T6-FX-04b` | 控件 `MirrorView`：把另一个控件再画一遍 | `src/ui/widgets/widget_mirror_view.c` |

用法在指南 02 的 §2.7、§2.8 和指南 03 的 §3.17。

## 2. 和以前不一样的地方

- **弹出层、输入法的窗口、文字的右键菜单和读屏的位置，现在跟着 `transform` 走。** 以前控件有 `transform` 时，它们还在没有变换的位置上。每次 `lnv_ui_update` 都核对，动画不排版时也跟着。`lnv_node_window_bounds` 没有改：它说好了是布局的位置。
- 单文件形式（amalgamation）里，`tools/shaderc` 给滤镜生成的头文件不再带用不到的函数：clang 会当成错误。

## 3. 代价

体积（Windows x64，Release，链接后；着色器带 D3D11、D3D12、Vulkan 三套，不编 Vulkan 的程序约少四成）：

| 程序 | 多出来 |
|---|---|
| 什么都不用的界面程序（对比第 21 批） | 约 5 KB：一半是弹出层、输入法、读屏跟着变换走，其余是滤镜会混合和多认一种 |
| 用到一种效果，或者自己写的滤镜 | 7.5 KB 公用的，加每种效果 9–20 KB |
| `lnv_canvas_push_warp_layer` | 50 KB：代码 14 KB，着色器 36 KB |
| `TiltView` | 上面的 50 KB 加 7 KB |
| `MirrorView` | 2.5 KB |

不用的不链接，`render2d.unused_styles`、`ui.unused_styles` 会查。

每帧在显卡上多花的时间（1920 × 1080，D3D11，RTX 4070 Laptop；没有集成显卡可量）：

| 画什么 | 毫秒 |
|---|---|
| 整屏一层，单遍的效果（暗角、波浪、色相） | 0.01–0.04 |
| 整屏，卷积、斜面 | 0.17、0.23 |
| 整屏，方向、缩放、旋转模糊 | 0.25、0.23、0.31 |
| 整屏，渐进模糊（16 遍） | 0.36 |
| 一张 400 × 300 的卡片，平的变成歪的 | 0.007 |
| 24 张 240 × 160 的卡片，平的变成歪的 | 0.026 |

纯软件绘制（WARP）时，整屏的长模糊要 130–200 毫秒，不要在没有显卡的机器上整屏用；一张歪着的卡片多 1.7 毫秒。

## 4. 检查

两轮独立审查（画布一份、界面一份）的意见都处理完了，见 `docs/handoff/2026-12-29-big-visual.md`。Windows 11、D3D11 和 D3D12、Debug：`render2d.d3d11.` 160 项、`render2d.d3d12.` 160 项、`ui.` 1698 项，全部通过；参考图 252 项，只有 `ui_tilt_light_125` 因为平放的卡片对齐了像素而重画。

未在 Vulkan、GLES3、Metal 上测试这一轮的改动：`warp_seams` 在 Vulkan 上没有跑成，本机没有软件 Vulkan 设备。Linux、macOS、ASan、Release 由架构师在合并前跑。

## 5. 没做的

- 封面流没有现成的控件：一排 `TiltView` 就是，指南里写了。
- `TiltView` 之间不互相穿插（`preserve-3d`）。
- `MirrorView` 的源大小变了时，它晚一帧跟上。
