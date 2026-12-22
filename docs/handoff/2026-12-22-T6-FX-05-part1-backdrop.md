# 交接：T6-FX-05 第 1 部分 背景滤镜（毛玻璃）

- 日期：2026-12-22（Claude）
- 状态：implemented (untested on iOS 真机、macOS 真机)
- 依据：RFC-0029 §4.1、§4.2

## 做了什么

- `include/lunivect/render2d.h`：`LnvCanvasBackdrop`、`lnv_canvas_backdrop_default`、`lnv_canvas_draw_backdrop`。
- `src/render2d/canvas.c`：找到 Backdrop Root、确定范围、把结果作为一个条目画回去。
- `src/render2d/filter.c`：滤镜链可以从画布内容开始，边缘取矩形外真实的内容；记录要重画哪些通道的哪些条目。
- `src/render2d/render2d.c`：把画条目的代码抽成一个函数，普通通道和重放共用；离屏通道按录制完成的先后执行。
- `src/render2d/shaders/render2d_backdrop.hlsl`：把结果画进圆角矩形。
- `src/render2d/shaders/render2d_filter.hlsl`：采样坐标先取整到像素中心（见下）。
- `tests/render2d/test_render2d_filters.c`：11 组测试 × 每个后端，与浮点参考逐像素比较。
- `benchmarks/render2d/bench_render2d_filters.c`：7 个新场景。

## 为什么不拷贝背景

各后端的交换链图像都不能采样，也不能当拷贝源。改成先画到中间纹理，会让不用玻璃的程序每帧也多一次整屏拷贝。重放只在用到玻璃时有代价，而且只画玻璃那么大的一块。

## 手机上发现的精度问题

Adreno 的双线性权重只有 8 位，像素坐标的插值又有一点误差，一比一采样时相邻像素会漏进来 1/256。普通目标上看不出，sRGB 目标的暗部会差 7–8 级（0 变成 7）。着色器现在先把坐标取整到像素中心，滤镜链的每一步都受益。剩下的差别来自手机 GL 驱动写 sRGB 本身的 1 级误差，三个通道累积到 4 级，测试对 sRGB 目标按 4 级判定。

## 测量

`bench-render2d-filters`，Release，1920×1080，中位数，减去同一页面不画玻璃的时间。页面是铺满画布的 2,000 个圆角矩形；20k 是 20,000 个。滤镜是模糊 σ 20 px 加提高饱和度。电脑是 RTX 4070 Laptop、Win11、200 帧；手机是 Adreno 750（API 36）、平板是 Adreno 650（API 33），60 帧，与不画玻璃的页面交替测。平板没有时间戳查询，是整帧耗时之差，误差约 1 ms。

| 场景 | 滤镜通道 | 电脑 D3D11 | 电脑 D3D12 | 电脑 Vulkan | 手机 Vulkan | 平板 GLES3（整帧） |
|---|---|---|---|---|---|---|
| 顶栏 1920×64 | 7 | 0.03 ms | 0.04 ms | 0.04 ms | 0.68 ms | 3.6 ms |
| 全屏 | 7 | 0.16 ms | 0.15 ms | 0.16 ms | 3.9 ms | 10 ms |
| 8 块 240×160 | 48 | 0.09 ms | 0.13 ms | 0.16 ms | 2.5 ms | 9.5 ms |
| 20k 页面，顶栏 | 7 | 0.04 ms | 0.13 ms | 0.05 ms | 1.3 ms | 6.5 ms |

录制与提交的 CPU 时间，电脑上每块玻璃多约 0.01–0.05 ms（2,000 个条目）；20,000 个条目时一块玻璃多约 0.5 ms，因为每次重放都要再过一遍全部条目。手机 Vulkan 上 8 块玻璃的 CPU 时间约 8.7 ms，主要在驱动里（KI-302）。稳定后每帧 0 次堆分配。

## 遗留

- 嵌套路径裁剪时，外层裁剪只作用于结果；普通图层里的玻璃画在半透明的根上时，根的清晰内容会从图层下面透出来。两者都写进了 RFC。
- 重放时跳过与玻璃不相交的条目；背后不变时复用上一帧；相邻玻璃共享一次重放。等有实际瓶颈再做。
- 液态玻璃 `lnv_canvas_draw_glass`、自适应着色、背景放大镜：第 2 部分。
