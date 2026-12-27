# 交接：T6-FX-06 · 描边、填充、混合模式、边框与渐隐边缘（RFC-0029 §5.0–5.4）

- **日期**：2026-12-27
- **分支**：`claude/T6-FX-06-strokes-fills`
- **状态**：implemented（untested on macOS、iOS 和 Android 平板；合并 `main`（#515）之后又跑了一遍），等审查
- **作者**：Claude

所有新画法在一页上：`docs/guides/images/render2d-styles.png`，说明和例子在 `docs/guides/02-render2d-and-text.md` §2.2。

## 现在的样子

| 函数 | 做什么 | 代码 |
|---|---|---|
| `lnv_canvas_stroke_shape` | 七种形状的描边：虚线、偏移、修剪、任意画笔 | `src/render2d/stroke.c`、`render2d_stroke.hlsl` |
| `lnv_canvas_fill_shape` | 图案、菱形渐变、画笔自己的变换、抖动 | `fill.c`、`render2d_fill.hlsl` |
| `lnv_canvas_draw_mesh_gradient` | 2×2 到 8×8 的网格渐变 | `mesh.c`、`render2d_mesh.hlsl` |
| `lnv_canvas_draw_border` | 四边各有宽度和颜色 | `border.c`、`render2d_border.hlsl` |
| `lnv_canvas_push_blend_layer` | 36 种混合模式 | `blend.c`、`render2d_blend.hlsl` |
| `lnv_canvas_push_edge_fade` | 边缘渐隐的图层，没有新着色器 | `edge_fade.c` |

`fx.c` 是它们共用的部分：按需创建的着色器、样式表、画笔。

## 需要知道的

- **不用就不带进程序。** `render2d.c` 和 `canvas.c` 只通过指针用到这些文件：`r->fx`（开始一帧、销毁、绑定样式表）和栈条目里的 `composite`、`pop`。直接引用一次，每个程序就都会带上几万字节的着色器。`render2d.unused_styles` 检查这一点。
- **样式表。** 线型和画笔存在 16 KB 的 uniform 里，实例只存编号。折线、路径和非圆的椭圆，几何可能留到以后的帧，存不了编号，所以它们绑定的表从自己的样式开始。这里出过错：一帧里有几种描边时，路径全用了第一种；测试每帧只画一条路径，没有发现，Golden 才看出来。
- **大的矩形描边画成四条边带**（`r2d_stk_frame`）：没有旋转、内部超过 2048 个像素时，内部不画。统计里的实例数因此是 4，不是 1。
- **长路径的几何会缓存**（不少于 256 段，第二次遇到时才存），键是点、变换、线宽、端点和接头。只改虚线偏移、修剪、颜色时，每帧只上传样式表。
- **路径和折线的粗细与已有函数不同**：`lnv_canvas_stroke_path` 画宽了 1 个物理像素（`KI-2190`）。
- **混合模式在公式跳变的地方留了余量**（RFC-0029 §5.1 第 4 条）。两份输入用最近点采样取：双线性采样在像素中心也会带进一点相邻像素，lavapipe 和 Adreno 上都出过错。
- **Adreno 的编译器会把 `line_point` 编译错。** 这个函数有很多分支，在虚线的最里层循环里调用时，Vulkan 和 GLES3 上都返回错的点，圆头虚线变成实线（Adreno 750 实测）。现在循环里只记下最近的两个端点，出了循环再算。不要把它放回循环里；改了描边的着色器，要在真机上跑一遍 `render2d.*.style_*`。
- **局部数组不要用循环变量作下标。** 改成按常数下标选取后，Adreno 750 上的虚线快了一倍。
- **着色器里不要比较两个算出来的数是否相等。** 长度为 0 的虚线（圆点）原来靠“两端相等”判断，lavapipe 用两种次序算这两端，路径上的圆点偶尔就少一个。现在由给定的长度判断。同类的写法在别处也会出错。
- **一个像素归哪一段**（着色器的 `owns`）：两段都够得着时按角平分线；超出一段的末尾时，另一段完整盖住才让给它。先前只比哪一段近，而近的那段可能在到达像素之前就结束了，于是尖角旁边和短的段之间有洞。改这里要跑 `style_stroke_tips` 和 `style_stroke_translucent`：前者看洞，后者看有没有画两次。虚线还剩一点缺口（`KI-2220`）。
- **GPU 的除法不精确。** NVIDIA 上 `148 / 148` 小于 1，`floor` 以后就差一整格；WARP、lavapipe 和 llvmpipe 都是精确的，CI 发现不了。整数除法写成 `floor((i + 0.5) / n)`。`style_fill_tiles` 要在真的显卡上跑才有意义（`LNV_TEST_D3D11_HARDWARE=1`）。
- **椭圆**：只有正圆转给 `lnv_canvas_stroke_ellipse`，它画细长的椭圆不对（`KI-2221`）。`INSIDE` 的线宽过椭圆两端的曲率半径时，改为沿轮廓画两倍宽再裁剪。
- **缓存建不出缓冲区时**照常画，从帧内存里取，并且在这条线还在用的时候不再试。
- **抖动的幅度是半级的 7/8**，不是半级：NVIDIA 显卡不在正好一半处舍入，纯色会有一部分像素差一级。

## 测试

- `render2d.*.style_*`，每个后端 36 个：描边对照展开的轮廓做超采样，混合对照 W3C 与 PDF 的公式，图案、渐变、网格、边框、渐隐各有独立写的 CPU 参考；每次内存分配失败一遍、设备丢失后重建、错误的参数。
- `style_stroke_dots`：圆点沿曲线小步移动，60 个位置，一个都不能少。
- `style_random`：两种目标格式各 160 个随机画布程序，和图层、裁剪、滤镜、已有的画法混在一起；四分之一带非有限或极大的数。
- `style_stroke_styles`：几种样式在一帧里和各画一帧逐字节相同，包括直线与折线共用一种样式、两次描边之间夹一次同样画笔的填充。
- `style_together`：每帧 36 到 40 个不同的画法，一起画的结果要和一个一个画逐字节相同，并排和互相重叠各比一次。
- Golden：`r2d_styles_{100,125,200}`。
- **CTest 条目**：每个后端拆成 `render2d_strokes`、`_fills`、`_blends`、`_random`、`_together` 五条。合成一条时，`win-msvc-asan` 的 Vulkan 超过 600 秒。Debug 和 sanitizer 构建里，随机程序从 160 个减到 40 个，`style_together` 从 12 轮减到 3 轮；36 种混合模式轮流用，测试自己检查每种模式、每种画法都用过。Vulkan 上“每次内存分配失败一遍”只试其中一部分（`sf_failure_step`），因为每次都要重新编译全部着色器；其他后端仍然每次都试。
- 故意改坏 42 处（着色器 17 处，C 代码 25 处），在 D3D12 上跑 `style_*`。有 10 处起初没被发现：9 处补了测试，1 处是多余的代码，删掉了；现在 42 处都会被发现。审查者另外改坏 38 处，发现 6 个缺口；审查之后新写的代码又改坏 20 处，发现 3 个缺口。都补了测试。

本机跑过的（审查的修改之后，已合并 `main`（#518））：

| 哪里 | 什么 | 结果 |
|---|---|---|
| Windows Debug、Release | 不带目标的完整构建；`render2d.*`：D3D11、D3D12（WARP）、Vulkan（NVIDIA）、GLES3（桌面 GL 3.3） | 112 + 112 + 112 + 91 |
| Windows Debug、Release | `ui.*`，不含 `ui.drag`（按规定不在这台机器上跑） | 1233 |
| Windows Debug | D3D11、D3D12 的全部参考图 | 216 |
| Windows Debug | D3D11、D3D12 用真的显卡，Vulkan 开验证层 | 各 112，没有报告 |
| Windows Debug，`LNV_RENDER2D_FILTERS=OFF` | `render2d.*` | D3D11、D3D12、Vulkan 各 55，GLES3 34。这种构建里从 `OVERLAY` 起的混合模式返回 `LNV_ERR_UNSUPPORTED` |
| Windows ASan | `render2d.*`、`ui.*` | 112 + 112 + 112 + 91；1233。没有报告 |
| Linux GCC（lavapipe、llvmpipe） | `r2d_*` 参考图；`render2d.vulkan.style_*` 和 `render2d.gles3.*` | 38；127 |
| Linux Clang，ASan + UBSan + Vulkan 验证 | `render2d.vulkan.*`、`render2d.gles3.*` | 112、91，没有报告 |
| 手机，Adreno 750，Android 16 | `render2d.*.style_*`：Vulkan、GLES3 | 33 + 33，审查之前的代码。审查之后没有在手机和平板上跑过 |

还有：单文件版（GCC，Clang，按 C 和按 C++）、clang-cl、NDK clang、指南的例子（C 和 C++）、`check_repo`、`check_abi`、生成的文件。

## 性能和体积

- 性能数字在 RFC-0029 §5.0，基准是 `bench-render2d-styles`。
- 没有调用这些函数的程序（MSVC Release，静态链接，和改动前比）：`hello-quad` 多 348 字节，`hello-ui` 多 528 字节。

## 没有做的

- 控件的 `edgeFade` 属性（编号 183 留给它）和 `lnv_scroll_area_push_view`：随后的 PR，等 `ScrollArea` 的其他改动合并。
- 箭头等端点装饰、控件的四边边框属性、控件的混合属性。
- Metal 参考图 `tests/golden/ref/metal/r2d_styles_*.png`：只能取自 macOS CI 的产物，在那之前 macOS 的 Golden 会失败。

## 登记的问题

- `KI-2190`：`lnv_canvas_stroke_path` 和 `MITER`、`BEVEL` 接头的折线宽 1 个物理像素。下一个分支修。
- `KI-2191`：展平路径时内存不足，报成 `LNV_ERR_LIMIT_EXCEEDED`。一起修。
- `KI-2220`：带虚线或修剪过的折线，在尖于约 30° 的拐角旁边、或者每段短于两倍线宽时，缺几个像素。
- `KI-2221`：`lnv_canvas_stroke_ellipse` 画细长的椭圆不对，早就有。

## 审查之后（2026-12-27）

审查发现 6 处画错，都改了，各有一个去掉修改就失败的测试：矩形粗虚线的尖角、长度全是 0 的“画”、折线拐角旁边的洞、轮廓起点附近的圆头、圆角伸到对边内缘之上的边框、重复图案在 NVIDIA 上整列透明的缝。同时改了：椭圆修剪动画的最后一帧、`INSIDE` 漏出椭圆、缓冲区创建失败、指南的两个例子、头文件和 RFC 里几处不准确的话。

开发时 `render2d.d3d12.style_stroke_memory` 失败过一次。原因是测试把回读缓冲区整块相比，包括每行末尾 128 个没有写过的字节；设备丢失后缓冲区是新的内存，这些字节就不同了（实测图像逐字节相同，填充有 4234 个字节不同）。测试现在只比图像。
