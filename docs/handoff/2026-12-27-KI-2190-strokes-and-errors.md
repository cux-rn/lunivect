# 交接：KI-2190、KI-2191、KI-2201、KI-2202 · 路径描边、画布的错误、大量曲线（RFC-0029 §5.6）

- **日期**：2026-12-27
- **分支**：`claude/KI-2190-path-stroke-width`（从 `claude/T6-FX-06-strokes-fills` 分出）
- **作者**：Claude

决定在 `docs/decisions/2026-12-27-one-command-less.md`，接口和性能数字在 RFC-0029 §5.6。

## 变了什么

| 哪里 | 以前 | 现在 |
|---|---|---|
| 画布里一个命令出错 | 整张不画，窗口空一帧 | 只少那个命令；`lnv_render2d_end` 返回 `LNV_OK` |
| push 失败 | 整张不画 | 到它的 pop 为止不画 |
| 控件少写或多写一个 pop | 整张不画 | 界面用 guard 包着每个控件，其余照画，日志里有类名 |
| `lnv_canvas_stroke_path` | 三角形，宽 1 个物理像素 | 直线段，每段一个实例，宽度正确，快约 4 倍 |
| 双色渐变 | 占渐变表的一行 | 颜色在实例里，不占 |
| 第 257 种渐变 | 整张不画 | 只用首尾两个颜色 |
| 新函数 | | `lnv_canvas_stroke_curves`、`lnv_canvas_push_guard`、`lnv_canvas_pop_guard` |

## 需要知道的

- **两种错误**：`c->error` 只放让整张画布作废的（没有内存、设备丢失、push 和 pop 对不上），`c->first_error` 是第一个错误，两类都算。新写的命令出错时照旧调用 `lnv_r2d_canvas_fail_`，由它分类，不要自己写 `c->error`。
- **每个 push 函数**都夹在 `lnv_r2d_push_begin_` 和 `lnv_r2d_push_end_` 之间。中途失败时，已经压进去的一半由 `end` 弹掉。新的 push 也要这样写。
- **日志去重看文字，不看里面的数字**（`lnv_r2d_is_news_`）。所以两种不同的错误，文字必须不同，只差数字会被当成同一种。
- **无穷远的角**：`lnv_r2d_push_item_` 会拒绝。新加的图元如果有自己的顶点着色器，盒子要如实填；算出 NaN 时比较都不成立，盒子看起来仍是有限的，要自己判断（`stroke.c` 里有例子）。WARP 遇到无穷大的顶点永远画不完，表现是程序停在 `lnv_gpu_begin_frame`，不占 CPU。
- **相邻两段怎样分像素**（`r2d_join_pieces`）：沿角平分线，按像素中心，两段用同样的三个数，所以每个像素正好属于一段。分界线故意偏 0.0137 像素，免得正好穿过像素中心。
- **什么时候仍用三角形**：`BEVEL`、超过 `miter_limit` 的尖角、比线宽还急的弯。这几种在内侧可能叠两次，半透明时看得出来，和以前一样。
- **`stroke_curves` 的带子可以很粗糙**，因为像素着色器用牛顿法求真正的距离。要让它在软件设备上更快，只能减少像素着色器的工作，三角形已经不多了。
- **曲线的两段之间**：每个像素归离它最近的那一段，容许差 0.25 段。弯曲半径小于半个线宽时内侧仍会叠两次。

## 测试

- `render2d.*.errors_*`：21 种画不了的命令、13 种失败的 push、日志、guard 的 11 种情形、300 种渐变、65 536 个点的路径、分块上传；内存不够时整张画布不画，下一帧恢复。
- `render2d.*.far_corners`：坐标大到溢出。单独一条 ctest，60 秒超时（本机 ASan 加软件 Vulkan 用 10 秒）：以后若放过一个，只有它停住，原因也清楚。
- `render2d.*.style_curves_*`：对照展开的轮廓，形状、变换、粗细、两端、次序、裁剪；300 条比画布长得多的随机曲线对照 `lnv_canvas_stroke_path`。这一项找出过一个错误：很急的弯正好落在两个取样点之间时，外侧缺一块，已经改正（`r2d_curves_turn`）。
- `render2d.*.style_stroke_triangles`：直线的面积、折线和曲线的宽度、过长的尖角。
- `render2d.*.style_random`、`style_together`：随机画布里加了曲线、旧的路径描边和带错误 pop 的 guard。
- `ui.effects.draw_errors`：一个控件犯 5 种错，窗口其余部分每个像素不变。
- 参考图只有 `r2d_v2_*` 变了，都是描边的边缘。
- `tests/abi/test_abi_layout.c`：`LnvRender2DStats` 末尾多了两个字段（64 → 72 字节）。它是 RFC-0021 §4.2 的第 ② 类，允许这样加长，但测试以前按固定大小锁它。现在和 `LnvGpuCaps` 一样锁：最小尺寸、冻结的 1.0 尺寸，以及全部字段的位置。

故意改坏 50 处（在 D3D12 的软件设备 WARP 上跑），49 处有测试发现。剩下的一处是分界线偏开的那 0.0137 像素：去掉它以后，描边、错误和随机画布的测试在 WARP、本机显卡（D3D11、D3D12、Vulkan）和本机的 GLES3 上都照样通过。它是防备别的设备的余量，没有测试守着。

## 指南的代价表

`docs/guides/07-custom-widgets.md` 7.16 里 `stroke_path` 那一行，用 `T5-UI-15` 的同一个程序、同一种机器重量：一条曲线从 22 和 53 微秒（显卡、软件设备）降到 2.4 和 3.7，从 30 KB 降到 1.5 KB；新加了 `stroke_curves` 一行。表里别的行没有改。上限表按新的错误模型改写。“每帧 256 MiB”那一行去掉了：数据现在分块上传，一帧 25 万条 `stroke_path`（384 MB）在 D3D11 显卡上画了出来。

## 没有做的

- **Metal 的参考图 `tests/golden/ref/metal/r2d_v2_*.png` 还是旧的**，描边变细以后对不上，要从 macOS CI 的制品里取新的。在那之前 macOS 的 `golden.metal.r2d_v2_*` 会失败。
- 未在 macOS、Android 手机和平板上测试。`render2d.*` 和 `ui.*` 只在 Windows（WARP、本机显卡、本机 GLES3）和 Linux（软件 Vulkan、GLES3，只有 `render2d.*`）上跑过；`ui.drag` 没有跑，它会用到真的拖放。
- RFC 里的三个性能目标没有达到，实测数字写在 §5.6.3、§5.6.4。
- 填充路径的渐变偏半个像素，以前就这样：`KI-2192`。
- `ROUND` 接头的 `lnv_canvas_stroke_polyline` 仍然每段单独画，半透明时接头处叠两次（RFC-0007 §4 写明的画法）。

## 开 PR 以后在 macOS 上查出来的一处（2026-12-27）

一条线原路折回时，拐角处两条边平行，交点的分母只剩舍入误差，交点落在 1e16 像素以外，画出横穿整个画面的尖刺。x86 上约 6% 的整数坐标会碰到，ARM 少一次舍入，几乎都会；`fuzz.r2d_path.replay` 在 macOS 上因此中断。现在分母不到 1e-9 就当作没有交点（`r2d_stroke_cross`，用例在 `path_tessellation_properties` 第 7 段，改前 6000 条里 385 条不对）。

4 张 Metal 参考图 `r2d_v2_*` 取自 macOS CI，和 D3D11、Vulkan、GLES3 的参考图最多差 2 级。
