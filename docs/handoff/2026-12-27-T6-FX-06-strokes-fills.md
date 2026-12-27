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
- **抖动的幅度是半级的 7/8**，不是半级：NVIDIA 显卡不在正好一半处舍入，纯色会有一部分像素差一级。

## 测试

- `render2d.*.style_*`，每个后端 33 个：描边对照展开的轮廓做超采样，混合对照 W3C 与 PDF 的公式，图案、渐变、网格、边框、渐隐各有独立写的 CPU 参考；每次内存分配失败一遍、设备丢失后重建、错误的参数。
- `style_stroke_dots`：圆点沿曲线小步移动，60 个位置，一个都不能少。
- `style_random`：两种目标格式各 160 个随机画布程序，和图层、裁剪、滤镜、已有的画法混在一起；四分之一带非有限或极大的数。
- `style_stroke_styles`：几种样式在一帧里和各画一帧逐字节相同，包括直线与折线共用一种样式、两次描边之间夹一次同样画笔的填充。
- `style_together`：每帧 36 到 40 个不同的画法，一起画的结果要和一个一个画逐字节相同，并排和互相重叠各比一次。
- Golden：`r2d_styles_{100,125,200}`。
- 故意改坏 42 处（着色器 17 处，C 代码 25 处），在 D3D12 上跑 `style_*`。有 10 处起初没被发现：9 处补了测试，1 处是多余的代码，删掉了；现在 42 处都会被发现。

本机跑过的（合并 `main` 之后）：

| 哪里 | 什么 | 结果 |
|---|---|---|
| Windows Debug、Release | 不带目标的完整构建；`render2d.*`：D3D11、D3D12（WARP）、Vulkan（NVIDIA）、GLES3（桌面 GL 3.3） | 109 + 109 + 109 + 88 |
| Windows Debug、Release | `ui.*`，不含 `ui.drag`（按规定不在这台机器上跑） | 1155 |
| Windows Debug | D3D11、D3D12 的全部参考图 | 212 |
| Windows Debug | D3D11、D3D12 用真的显卡，Vulkan 开验证层 | 各 109，没有报告 |
| Windows Debug，`LNV_RENDER2D_FILTERS=OFF` | `render2d.*` | D3D11、D3D12、Vulkan 各 52，GLES3 31。这种构建里从 `OVERLAY` 起的混合模式返回 `LNV_ERR_UNSUPPORTED` |
| Windows ASan | `render2d.*`、`ui.*` | 109 + 109 + 109 + 88；1155。没有报告 |
| Linux GCC（lavapipe、llvmpipe） | `r2d_*` 参考图；`render2d.vulkan.style_*` 和 `render2d.gles3.*` | 38；121 |
| Linux Clang，ASan + UBSan + Vulkan 验证 | `render2d.vulkan.*`、`render2d.gles3.*` | 109、88，没有报告 |
| 手机，Adreno 750，Android 16 | `render2d.*.style_*`：Vulkan、GLES3 | 33 + 33 |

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

开发时 `render2d.d3d12.style_stroke_memory` 失败过一次。原因是测试把回读缓冲区整块相比，包括每行末尾 128 个没有写过的字节；设备丢失后缓冲区是新的内存，这些字节就不同了（实测图像逐字节相同，填充有 4234 个字节不同）。测试现在只比图像。
