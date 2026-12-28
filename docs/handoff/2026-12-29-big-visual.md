# 2026-12-29 画面全部做完（大段一，第 23 批的剩余意见和第 24 批）

分支 `claude/big-visual`。整段共用这一份交接。

## 1. 第 23 批审查的剩余意见

两份独立审查的意见都逐条核实过。画布一侧的提交是 `848b0c47b`，界面一侧是 `0d2c06907`，测试是 `7c190ad48`。

和以前不一样的地方：

- 平放的扭曲图层对齐画布的像素：`TiltView` 里的卡片回正以后，字和没有放进去时一样清楚，在 1.25 倍下也是。参考图 `ui_tilt_light_125` 因此重画（D3D11、D3D12）。
- `LNV_CANVAS_WARP_HIDE_BACK` 不把画布自己的镜像当成背面。
- `TiltView` 只量前两个孩子；换面不播进场和退场；退场时保持歪着的样子；方向键和软键盘按看得见的位置算。
- 滤镜的纹理被应用销毁以后，界面不用那个滤镜，日志说一次。以前每一帧都画不出来。
- `lnv_effect_displace` 没有图时原样；`pixelate`、`dots` 的格子从 1 到 2 像素慢慢出现。

不改的：审查者的探针里“两张卡片重叠时，露出来的地方点不到后面那张”。`TiltView` 平放时的框自己接点击，和所有容器一样；要点得穿就写 `hitTestVisible = false`，指南 §3.17 写了，用例 `ui.tilt.seen_is_met` 查两种情况。

登记了 `KI-2243`（重复边缘的模糊按整个图层要显存），以前就有。

## 2. 玻璃（RFC-0054 §2、§3）

`GlassView`、`lnv_effect_legible`、`lnv_effect_magnify` 做完，指南在 `03` 的 §3.18 和 `02` 的 §2.7，参考图 `ui_glass_light_125`、`ui_glass_dark_100`。

通读 `widget_glass_view.c` 时查出并修掉的错，每处都有用例，故意改坏能发现：

1. `MirrorView` 只照组里的一块时，那一块不画玻璃。
2. 两块各自写了内容相同的 `backdropFilter`，靠近了也不连：以前比的是指针。
3. 整组退场时，各块突然分开。
4. 派生类退场时，玻璃消失，只剩底色。
5. 被拿出界面再放回，或者打开减少动画时，高光不转回去。
6. `backdropFilter` 的纹理销毁以后整个界面画不出来；现在退回主题的滤镜。

速度（`bench-ui-glass`，Release，1920 × 1080，RTX 4070 Laptop，D3D11，中位数，毫秒）：

| 画什么 | 显卡多花 | CPU 总共 | 不用玻璃时 CPU |
|---|---|---|---|
| 一条 800 × 72 的工具条 | 0.028 | 0.23 | 0.21 |
| 20 块 240 × 160 | 0.31 | 0.67 | 0.21 |
| 20 组，每组 3 个按钮 | 0.24 | 0.72 | 0.22 |
| 一组 20 块，散在整个窗口 | 0.70 | 0.61 | 0.21 |

纯软件绘制（WARP）时，一条工具条多 4.9 毫秒，20 块多 27 毫秒。没有集成显卡可量。

## 3. 窗口材质（RFC-0054 §4），Windows

`LnvWindowDesc.material`、`lnv_window_set_material`、`lnv_window_material`、`lnv_platform_window_set_material`、`LnvPlatformCapsEx.window_materials`、`lnv_ui_set_window_ground`。指南在 `03` 的 §3.19。和草稿不同的地方写在 RFC-0054 §4 末尾。

- 系统调用在 `src/platform/window_material_win32.c`，走一张函数表，测试换成自己的；深浅、高对比度和被拒绝时怎么办在 `src/app/window_material.c`。
- 跑过的：`material.window`、`material.win32`、`material.theme`、`ui.glass.window_ground`，故意改坏 7 处都能发现；都不开窗口。
- **没有跑过的**：`conformance.app.material`（隐藏的真窗口）；`backend_sdl3.c` 里换边框样式（`lnv_sdl_win32_give_frame_`）和系统切换深浅后改回来的两段，只编译过；拖动大小时的闪烁没有量。
- **没有人看过样子**。`examples/material-demo` 的界面离屏画出来检查过（用透明的底代替材质），程序本身没有启动过。要看的东西写在每个窗口里。
- 两个新文件 2.4 KB，超过 RFC 的 1.5 KB。

## 4. 两份设计：色彩管理、SVG 导入（只有文档，没有代码）

- `docs/rfc/0055-color-management.md`（`T6-RFC-04`）：工作空间是 sRGB 编码、允许小于 0 和大于 1 的浮点，所以只含普通颜色的界面在宽窗口里和现在一样；窗口上一个开关 `LnvWindowDesc.color`；默认的窗口不变。分六批做，见 §12；HDR 视频的色调映射（第 4 批）不依赖别的批，普通窗口里就看得出差别。
- `docs/rfc/0056-svg-import.md`（`T6-PAR-11`）和 `docs/adr/0023-xml-for-svg.md`：`.svg` 编成一段只读的绘制数据，离线工具 `svgc` 编进程序时不带解析器；XML 自己写最小子集，Expat 量出来 142–165 KB。
- 写之前核对过的官方文档列在两份 RFC 的“出处”。没有核对成的：`DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2` 没有网页，以 SDK 头文件为准；除 Windows 以外的平台都没有真机。
- 写的时候查出的一处现状：画布填充和自己相交的路径时画得不对（切耳朵的退路，`src/render2d/path.c:1006`），描边在不等比缩放下粗细按平均算。SVG 的解析负责绕开，见 RFC-0056 §3.3 第 6、8 条。
