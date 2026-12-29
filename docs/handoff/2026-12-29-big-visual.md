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
- **没有跑过的**：`conformance.app.material`（隐藏的真窗口）；`backend_sdl3.c` 里换边框样式（`lnv_sdl_win32_give_frame_`）和系统切换深浅后改回来的两段，只编译过；拖动大小时的闪烁没有量，负责人用眼睛看过，没有闪。
- **负责人看过样子**（2026-12-29，Windows 11，`examples/material-demo`），回复“都正常”：窗口 1、2 淡淡透出壁纸，窗口 3 透出后面的东西而且是模糊的；快速拖动边框不闪黑、不露出桌面；切换深浅后文字看得清，1–3 的标题栏跟着变。未在 Windows 10、多显示器、系统关掉透明效果时测试。
- 两个新文件 2.4 KB，超过 RFC 的 1.5 KB。

## 4. 两份设计：色彩管理、SVG 导入（只有文档，没有代码）

- `docs/rfc/0055-color-management.md`（`T6-RFC-04`）：工作空间是 sRGB 编码、允许小于 0 和大于 1 的浮点，所以只含普通颜色的界面在宽窗口里和现在一样；窗口上一个开关 `LnvWindowDesc.color`；默认的窗口不变。分六批做，见 §12；HDR 视频的色调映射（第 4 批）不依赖别的批，普通窗口里就看得出差别。
- `docs/rfc/0056-svg-import.md`（`T6-PAR-11`）和 `docs/adr/0023-xml-for-svg.md`：`.svg` 编成一段只读的绘制数据，离线工具 `svgc` 编进程序时不带解析器；XML 自己写最小子集，Expat 量出来 142–165 KB。
- 写之前核对过的官方文档列在两份 RFC 的“出处”。没有核对成的：`DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2` 没有网页，以 SDK 头文件为准；除 Windows 以外的平台都没有真机。
- 画布不能准确填充和自己相交的路径（RFC-0007 §7 早就写明的限制），SVG 文件里会有这样的路径。由 SVG 的解析先整理成不相交的轮廓，画布不改，见 RFC-0056 §3.3 第 8 条。

## 5. HDR 和广色域视频（RFC-0055 第 4 批）

PQ、HLG、BT.2020、Display P3 的视频以前当成普通视频画，发灰、发淡；现在按参考算法转换，高光压到屏幕能显示的亮度。普通窗口里就有效果，不用应用改代码。标成普通 BT.709 的视频一个像素都不变。

- 转换在 `render2d_yuv.hlsl`，对着 `tests/render2d/test_render2d_color.c` 里双精度的参考算法检查，RFC-0055 §9 的数值表是其中一个用例。
- 原色和两个亮度从 MP4 的盒、AV1 的元数据、Media Foundation 的输出类型读；`lnv_media_video_frame_hdr` 交给自己画的应用。
- Windows 上 10 位的 HEVC 以前被截成 8 位，现在解码成 `P010`。
- `LnvRender2DTarget` 已经有 `encoding`、`white_nits`、`headroom`，视频在宽目标里直出；画布其余部分是第 1 批。
- **只在一台 Windows 机器上试过的**：HEVC 的 HDR（本机生成的片子，不进仓库，因为夹具只收免版税的编码）。**没有测过**：Metal、GLES3、GL33 的着色器，macOS 和 Android 的硬件解码（`hvcC` 认出 10 位以后，macOS 会改要 10 位输出）。

## 6. 画布里的宽颜色（RFC-0055 第 1 批）

画布能画 sRGB 没有的颜色和比白还亮的颜色：目标是 `RGBA16_FLOAT` 加 `LNV_GPU_ENCODING_EXTENDED_SRGB`，画笔用 `lnv_paint_wide`，最后 `lnv_render2d_output` 换算成屏幕要的值。普通目标上画的是最接近的普通颜色。窗口自己做这些是第 2 批，现在要自己管目标。

- **普通目标逐位不变**：三个后端的参考图一张没动。同样的场景画到宽目标再换算回 8 位，和参考图比，规则和参考图一样；两个场景放宽，原因在 RFC §17。用 `LNV_GOLDEN_WIDE=1` 跑，CTest 里叫 `golden.wide`，输出在 `golden-out/<后端>-wide/`。
- 滤镜和混合模式不改 P3 和比白亮的颜色，除非公式本来就要改（RFC §6）。自己写的滤镜会收到小于 0、大于 1 的颜色，指南 02 里写了。
- `lnv_r2d_take_light_` 是给 App 用的内部函数：上次问过以后画过的最大亮度，`auto` 靠它。
- 3D：`LnvR3dTarget.encoding`。顺手修了 KI-2244（视口外的清除色没有编码）。
- 新参考图 `r2d_wide_100`：D3D11、D3D12、软件 Vulkan 已画；**GLES3、GL33、Metal 的要架构师画**。这三个后端的着色器生成了，没有在上面跑过。

## 7. 跟着屏幕的窗口（RFC-0055 第 2 批），Windows

`LnvWindowDesc.color = lnv_window_color_auto()` 一行：窗口用上屏幕有的颜色和亮度，换屏幕、开关 HDR 时跟着变；普通屏幕上就是普通窗口，没有中间纹理，也没有多出来的一遍。不写 `color` 的窗口和以前完全一样。

- 分三层：`src/gpu/common/swapchain.c` 换颜色空间（后端是可选的一对函数），`src/platform/window_color*.c` 查屏幕（系统调用在函数表里），`src/app/window_color.c` 决定什么时候要什么。只有叫了 `lnv_window_color_*()` 的程序才链接后两层。
- DXGI 的 `CheckColorSpaceSupport` 看的是**当前缓冲的格式**：8 位时问线性 scRGB 得“不支持”。所以先 `ResizeBuffers` 换格式再问，不行再换回来。
- 测试：`gpu.common.swapchain_color_space`、`color.window`、`color.win32`、`app.window_color`（假的平台加假的 GPU，跑完整的 App 循环，不开窗口；最后一条用真的 GPU 画进纹理，核对屏幕收到的亮度）。
- **没有跑过，要架构师跑**：`gpu.d3d11.swapchain_color_space`、`gpu.d3d12.swapchain_color_space`、`gpu.vulkan.swapchain_color_space`（隐藏的真窗口）、`conformance.app.color`（会开一个小窗口）。
- **没有人看过样子**：`examples/color-demo`，怎么看写在窗口里。最好在开着 HDR 的屏幕上看，再拖到另一块屏幕、开关 HDR、调“SDR 内容亮度”。
- 已知的限制：窗口不出帧、也没有被激活时，在系统设置里拖“SDR 内容亮度”，要到窗口下次激活才跟上（RFC §10.1）。

## 8. 图片的颜色（RFC-0055 第 3 批）

`LnvImageDecodeDesc.color = lnv_image_color_srgb()` 一行：带 P3、Adobe RGB 等说明的图片颜色对。要留住 sRGB 之外的颜色和 HDR 的亮度，用 `lnv_image_decode_wide`，画的时候用 `LNV_RENDER2D_IMAGE_RGBA16F`，比白亮的再用 `lnv_render2d_image_create_hdr`。不写 `color` 的和以前逐字节一样。

- `src/image/image_color.c` 从容器里找说明、转换；`src/image/icc.c` 读配置文件；`src/render2d/image_hdr.c` 画比目标亮的图片，借视频的着色器。三个都是用到才链接。
- 期望值由 `tests/image/make_color_images.py` 算，它不看 C 的代码；测试图和 `image_color_expected.h` 都由它生成，改了要重跑它。
- 顺手修了 KI-2245（带配置文件又带透明的无损 WebP 解不开）。
- fuzz：`fuzz_image_color`、`fuzz_icc`，ASan + UBSan 各跑了 5 分钟，没有发现。
- 浮点图片的绘制在 D3D11、D3D12、软件 Vulkan 上测过；**没有在 GLES3、GL33、Metal 上跑过**。
- 故意改坏过 70 处左右；没有用例能发现、又会让用户看到错的都补了。剩下没有用例的一处：图片提供者按两倍内存估算要转换的图片，只影响同时解码几张。

## 9. 界面和布局里的宽颜色（RFC-0055 第 5 批）

`lnv_value_color_wide(lnv_color_p3(…))` 写进颜色或画笔的属性、主题令牌；布局文件里写 `"color(display-p3 1 0.45 0.1)"`、`"oklch(0.72 0.19 45)"`。

- 值里带着最接近的 sRGB 颜色（`LnvValue.u.wide.nearest`），由造值的人算好；控件内部用 `lnv_uival_color8_` 拿它，所以控件的画法一行没改。
- 节点自己画的底色、边框和 `Text` 的字是宽的；主按钮的底色由主题规则给，也是宽的。开关、进度条这些控件内部画的是最接近的 sRGB。
- 用了 sRGB 放不下的颜色的 `.lnvlb` 是版本 2，别的仍是版本 1、逐字节不变（`specs/lnvlb-format.md`）。
- 参考图 `ui_wide_accent` 画了 D3D11、D3D12、软件 Vulkan；**Metal、GLES3 的要架构师画**。
- PropertyGrid、`ColorPicker` 仍然只编辑 sRGB。

## 10. 指南、画廊、体积（RFC-0055 收尾）

- 指南 §3.20“颜色：广色域和 HDR”，从“我只想让照片颜色对”到自己画高光；每个例子都单独按 C17 和 C++17 编过。
- 画廊的“颜色”一页（参考图 `gallery_color_100`，D3D11 和 Vulkan）；画廊的窗口现在用 `lnv_window_color_auto()`。
- 体积、速度的实际数在 RFC §13。三项超过目标：开窗口颜色的程序 24 KB、图片颜色 19.5 到 22 KB、视频着色器每种格式 4 到 8 KB，都压过一次，原因写在表里。
- 压的时候改了结构：视频的录制、管线、着色器搬到 `src/render2d/yuv.c`，用到才链接，第一次画才建；输出的两个着色器变体合成一个。
- 要架构师画的参考图：GLES3、GL33、Metal 的 `r2d_wide_100`、`ui_wide_accent`，Metal 的 `gallery_color_100`。
- 要架构师跑的用例：`gpu.{d3d11,d3d12,vulkan}.swapchain_color_space`（隐藏窗口）、`conformance.app.color`（小窗口）。
- `examples/color-demo`、`apps/gallery` 没有启动过；真的广色域屏、HDR 屏上未测试。Metal、GLES3、GL33、macOS、Android、iOS 上未测试。

## 11. SVG 图标和插图（RFC-0056，四批）

`lnv_add_svg(my-app HEADER icons.h PREFIX app_icon_ FILES ${icons})` 把一个文件夹的 `.svg` 编进程序；运行时读用户给的文件用 `lnv_svg_load`，要链接 `Lunivect::Ext::Svg`（`LNV_ENABLE_SVG`，默认关）。指南 §3.21 有三条完整的路。

- 三层：`src/ext/svg/`（读取，只用 Core，`tools/svgc` 直接编它的源文件）→ 一段 LNVD 数据 → `src/render2d/drawing*.c`（检查一次，以后播放时相信它）。内部函数一律 `lnv_svg_*_`，`tools/checks/check_svg_symbols.py` 守住不引用文件、网络、进程的函数。
- 拉伸的渐变、虚线、蒙版要各自的着色器，分成三个部分（`lnv_drawing_part_fills`、`_strokes`、`_masks`）；`svgc` 按文件里有什么写进生成的代码，`lnv_svg_load` 三个都带。
- 统计（RFC §10）：真实的插图里 `pattern`、`marker`、`mix-blend-mode`、渐变焦点都不到 2%，第一版不做，遇到时报告省略。
- 和 resvg 0.50.0 对照：`tests/golden/ref/resvg/` 的期望图由 `tools/golden/resvg_refs.py` 生成。1372 个真实文件的墨量比中位数 0.9985，还不准的地方在 RFC §13。
- 对照时发现画布和上传的四个错，和 SVG 没有关系的程序也会碰到：KI-2246、2247、2248、2249，都修了。fuzz 又发现 KI-2250（自己相交成千上万次的路径一帧画几分钟），也修了；不相交但很难切的大图形仍然慢，`TD-036`。`r2d_v2_*` 因此变了，D3D11、D3D12、软件 Vulkan 重画过。
- 画布记录路径快了 25% 到 35%；一屏静止的图标见 §12。
- 体积（RFC §7）：不用图的界面程序多 8 KB，其中 7.6 是上面三个修正；用图标的多 19 KB；读取模块 78 KB（目标 22，按体积优化过），加上着色器，运行时读文件的程序一共多 530 KB。
- fuzz：`fuzz_svg`、`fuzz_drawing`、`fuzz_r2d_path` 在 WSL 里 ASan + UBSan 各 10 分钟以上，没有发现。
- 画廊的“SVG”一页、`examples/svg-demo` 只编译，没有启动过；画廊那一页由离屏用例画过参考图。
- 要架构师画的参考图：GLES3、Metal 的 `r2d_v2_*`，Metal 的 `gallery_svg_100`、`gallery_svg_dark_125`。`golden.*.svg_resvg` 在 GLES3、GL33、Metal 上没有跑过；它和 resvg 的图比，不用重画。
- macOS、Android、iOS、Linux 的窗口上未测试。

## 12. 图形留到下一帧（`TD-035`，`src/render2d/kept.c`）

第二帧还来的图形留下来：小的、一种颜色的变成 A8 图集里的像素，其余留三角形。规则和上限在 RFC-0056 §7，没有公共接口。

| 200 个静止的图标，每帧 CPU（Release，毫秒） | 16 | 24 | 32 | 48 像素 |
|---|---|---|---|---|
| Lucide（线） | 2.90 → 0.24 | 3.08 → 0.26 | 3.18 → 0.28 | 2.29 → 0.41 |
| Material（填充） | 2.05 → 0.14 | 2.98 → 0.14 | 4.14 → 0.14 | 6.79 → 0.14 |

- 一直在变的内容慢 1% 到 4%；上传从 4.6–13 MB 降到 25–420 KB。
- 参考图：`LNV_GOLDEN_KEPT=1` 让图形第一次出现就留、并从留下的东西画（CTest `golden.kept`）。D3D11、D3D12、软件 Vulkan 各 129 张，125 张逐像素相同，`r2d_v2_100/125/150/200` 有 25 到 104 个像素差 1 级（几层三角形各取整一次，和只取整一次的差别）。
- 体积：界面程序多 9 KB（`hello-ui`），只用画布、不画图形的程序多 0。
- 顺带修了 `KI-303`：D3D12 上建纹理时没有内存会崩溃，这里的内存用例一碰就倒。
- 用例 `render2d.<后端>.kept_*`：样子、变化的内容、两个窗口不同缩放、图形太多、文字优先、键相同内容不同、逐次分配失败、设备丢失、8 MB 上限。Metal、GLES3、GL33 上没有跑过。

## 13. `Viewport3D`（`T6-VAL-01`，RFC-0024 §5）

界面里的 3D 画面：登记、建控件、`lnv_viewport3d_bind` 给它一个场景，三步。指南 §3.22；自己用显卡画的控件看 07 章 7.15。

- 怎么做的：`lnv_ui_draw` 开始记录 2D 之前，对看得见的控件叫一次 `prepare`（`src/ui/ui_prepare.c`）。那时 2D 的通道还没有开，视图另取一个命令缓冲画进自己的纹理，`draw` 里贴上去。应用什么都不用叫，三种循环都一样。
- 场景变没变由它自己说：`Scene3D` 和 `Render3D` 的每个改动都通知在看它的视图（`src/core/watch.h`），视图因此只在变了时画，场景先销毁也安全。
- 离开视野两秒、窗口最小化：放掉纹理。大小在变时先拉伸旧的一张。
- 参考图 `v3d_plain_100`、`v3d_plain_125`、`v3d_layers_100` 和画廊的 `gallery_3d_100`：D3D11、D3D12（画廊没有 D3D12）、软件 Vulkan 画过。**GLES3、GL33、Metal 的要架构师画**。
- 体积在 RFC-0024 §5.9。
- 故意改坏 31 处，用例发现 29 处；剩下的两处是等价的改动。所有用例关掉设备时都查有没有漏掉的显卡资源。
- 静止十秒以后，把画的时候用的中间纹理也放掉（多重采样、深度、辉光、级联阴影），只留画好的那一张；再动时重建。2560×1440 在 Direct3D 12 上省 172 MB，之后第一帧多 6 毫秒左右；Direct3D 11 的驱动不把这些内存还回去（数字和量法在 RFC-0024 §5.5）。
- 负责人 2026-12-30 在 Windows 11 上看过 `examples/model-viewer`：转动、平移、缩放的手感、拖边框改大小、换背景都正常。真的手机、触摸屏、DockSpace 里拖动时的样子未测试。

## 14. 三维的基准，和它查出来的错（`T6-VAL-01`）

- `bench-render3d` 画两个自己生成的场景；`bench.py --suites r3dmodel,r3dvoxel`，每项最多 8 秒。`--quiet-file`（或环境变量 `LNV_BENCH_QUIET_FILE`）指的文件存在时什么都不量，返回 3。`--picture` 存下最后一帧，看得见量的是什么。
- R1、2560 × 1440：两个场景每帧 P99 都在 1.5 毫秒以内（`docs/performance/01-budget.md` §5.3）。核显、手机、Metal 未测。
- **查出一个错**：`Viewport3D` 在 Release 里可能一帧都不画。它拿没有填 `size` 的结构去问显卡的能力，答案看栈上碰巧有什么；MSVC 的 Debug 会把栈填成能用的值，所以测试全过。已修。`check_repo.py` 第 22 条看着这种写法，另外两个测试文件里也查到同样的。
- 因此这一轮在 Release 里也跑了：界面 1719 项、Render2D 568 项、图片 67 项、参考图 403 项、三维 61 项，0 失败。以后每一节做完都在 Release 里跑一遍相关的测试。

## 15. 渲染线程：量过了，1.0 不做（`T6-RFC-05`）

- 结论和数字在 `docs/rfc/0057-render-thread.md`。能搬走的“翻译 + 提交”P99 最多 0.59 毫秒，是 144 Hz 一帧的 8.5 %，标准是三成；8640 帧没有一帧掉。界面线程卡住 50 毫秒时画面停 58 毫秒左右，只搬翻译和提交救不了它。
- 程序是 `bench-frame-parts`，`bench.py --suites frameparts`；`--picture` 存下最后一帧。
- 真窗口里的 Present 架构师 2026-12-30 量过（165 Hz）：D3D11 的 P99 最多 0.14 毫秒；D3D12 的 1.65–2.70，约 3 % 的帧里 `IDXGISwapChain::Present` 自己花 2 毫秒，过了事先写的标准。仍然不做，是架构师看了数字以后定的，理由在 RFC-0057 §3。原始输出 `reports/2026-12-30-frameparts-window/`。`bench-frame-parts --window --csv <文件>` 以前什么都不写，现在写（这一处只编译过，没有开窗口试）。两块刷新率不同的屏幕、手机未测。
- 桌面上顺手记的：200 个图标加一块玻璃时每帧 8 个绘制目标、2.4 MB 中间纹理；另外四个场景里 Render2D 只有 1 个、没有中间纹理（3D 视图自己的目标不在内）。给 `T6-REF-02` 用。
- 顺手修了 `KI-2251`：进度很小时进度条露在圆角轨道外面。

## 16. 动画状态机（`T6-PAR-10`，RFC-0058）

一个控件写下几个状态、每个状态里各节点的属性、怎么从一个走到另一个；应用只说“现在怎样、发生了什么”。指南 §3.23，设计 `docs/rfc/0058-animation-state-machine.md`（Accepted，做的时候改过的地方都写在里面）。

- 四批：`Node` 的 `translateX`、`translateY`、`rotate`、`scale`；C 接口 `lunivect/ui_machine.h`；布局文件里的 `machine`；检查器、画廊“动效”页的一张卡片、例子 `examples/machine-demo`。
- 打断时从画面上的位置和速度接着走。换状态时目标没变的属性照原来的时间走完。跟着手指的，松手时用最近一小段时间的速度（和触摸滚动同一份代码），停住再松手是 0。
- 1000 个状态机同时在动，每次更新 0.55–0.68 毫秒（Release，R1）。
- 体积比估计的大（RFC-0058 §10 写了原因）：C 里用 37 KB；布局里用，只读 `.lnvlb` 54 KB，读文本 87 KB。不用的程序：读 `.lnvlb` 的多 1.5 KB，读文本的多 0.5 KB（review-07 第 3 条以前是 19 和 46）。
- 已知的小边界：一个节点后来被移到别的父节点下面，又被那边的状态机写同一个属性时，不会报错，后更新的生效；跟着输入走又写了延迟的弹簧，等的时候带着原来的差跟着输入动。
- 负责人 2026-12-30 在 Windows 11 上看过 `examples/machine-demo`：四样都正常。那次提的意见改了：减少动画时表示“正在进行”的圆环照转。触摸屏、手机、Metal、GLES3 上未测试。

## 17. 在别处跑过的，和合并前还要跑的

下面都是架构师 2026-12-30 跑的；之后的提交只在写代码的 Windows 机器上跑过相关的用例。

**跑过的**

| 哪里 | 提交 | 结果 |
|---|---|---|
| Windows，真的显示器 | `4b376a05c` | `gpu.d3d11.`、`gpu.d3d12.` 整组（含 `swapchain_color_space`）、`conformance.app.color`、`conformance.app.material`、`platform.window_material`、`platform.window_color`：0 失败。真窗口的 Present 见 §15 |
| Linux（WSL2，lavapipe；GCC release，Clang debug、ASan、TSan；X11、Wayland、GLES3 开窗口、MPRIS、SDK 安装） | `4df2eb804` | 查出的都改了，**改完以后还没有重跑**：3D 视图的采样数、释放后读一次、空指针取下标、KI-2143、SVG 的符号检查、两处测试里次序不定的随机数、三条没有登记的用例。没有我们的数据竞争 |
| macOS | `177b07468`，警告不当错误 | 查出的都改了，**改完以后还没有重跑**：编辑器里 `machine` 误报 `LNVL3015`、没有用到的函数（界面参考图漏了后端）、`app.window_color` 的假设备 |
| Android 平板（Adreno 650，Android 13，只有 GLES 3） | `037318a0c` | KI-2254 改了，架构师在平板上试过；KI-2255 登记了，没有改；测试自己的问题改了，**改完以后还没有重跑** |
| Android 手机（Adreno 750，Android 16，Vulkan 和 GLES 3） | `037318a0c` | 同上，除了那两条 |

两台安卓上还有几张画面和参考图差 1 到 4 级颜色：`warp_turned`、`kept_shapes_linear`、`effects_own_linear`、`text_ex_aligned_and_marks`、`r2d_effects_100`、`ui_text_area_wrap_sel`；`ui_text_effects_dark_125` 里有一行字正好落在半个像素上，取整到了另一边。都是芯片的浮点不同，看不出来，容差不改。`ui.text.drawn_in_every_widget` 的 `VideoView` 多半也是（桌面上那里差 1 级，两个像素），用例现在会说出差多少、在哪里，下次在手机上跑时看一眼。

参考图：GLES3 的 14 张、Metal 的 20 张都收了，和 Vulkan 的比过，差超过 2 级的像素最多 9 个（`ui_tilt_light_125`）。这一段新加的图里只缺一张：GLES3 的 `ui_progress_calm_125`（那次跑 Linux 以后才加的）。

**合并前还要跑的**

| 哪里 | 命令 |
|---|---|
| Windows，会开窗口 | `ctest -R "^gpu\.vulkan$"`、`ctest -R "^(conformance\.platform\|conformance\.app)$"`、`lnv_gallery_tests --filter app.gallery.multi_window_10` |
| Linux | 整套 `ctest --preset linux-gcc-release`、`linux-clang-debug`、`linux-clang-asan`、`linux-clang-tsan`（窗口用例在 Xvfb 和 Weston 里各一次，和 CI 一样） |
| macOS | 整套 `ctest --preset macos-clang-debug`、`macos-clang-release`。`golden.metal.ui_progress_begun`、`golden.metal.ui_every_frame` 是新加的，没有跑过。硬件解码 10 位输出没有试过 |
| GLES3 | 先画参考图 `ui_progress_calm_125`（`python tools/golden/update.py <构建目录> golden.gles3.ui_progress_calm`，要 `LNV_TEST_GLES3_REQUIRED=1`）；`golden.gles3.ui_progress_begun`、`golden.gles3.ui_every_frame` 是新加的，没有跑过 |
| Android | 两台整套。`Viewport3D` 的触摸、液态玻璃和滤镜的速度归大段二 |

**看样子**（负责人）：`accept\model-viewer.exe`、`machine-demo.exe` 2026-12-30 看过，提的意见都改了。`color-demo.exe`、`svg-demo.exe` 只编译过，没有启动过。
