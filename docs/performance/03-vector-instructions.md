# Performance 03 · 向量指令

> 数字来自 `benchmarks/core/bench_vector.c`（`bench-vector`），2027-01-02，GitHub 的 `windows-11-arm`（Cobalt 100，4 个核，MSVC 19.52 和它带的 clang-cl，Release）。
> 原始输出：[`reports/2027-01-02-vector-arm64/windows-11-arm.txt`](../../reports/2027-01-02-vector-arm64/windows-11-arm.txt)。每项两轮，下面取第一轮，两轮相差不到 10%（MSVC 的 96 到 48 kHz 是 15%）。
> 这是虚拟机，没有在真机上试过。

## 1. 哪里手写了向量指令

| 地方 | x64 | ARM64 |
|---|---|---|
| 矩阵乘矩阵、矩阵乘向量（`src/core/math.c`） | SSE2 | NEON |
| 音频重采样的两种内积（`src/audio/resampler_speex.c`） | SSE（上游的 `resample_sse.h`） | NEON。上游只有其中一种，而且是 GNU 汇编；另一种和 MSVC 用的那份是我们写的 |
| 混音、音量、限幅 | 没有 | 没有 |
| 图片的缩放、预乘、颜色转换 | 没有 | 没有 |

`LNV_HAS_NEON`（`config.h`）在 MSVC 的 ARM64 上为真，程序自己也能问：`lnv_math_simd_name_()`，`bench-vector` 打印的第一行就是它。

## 2. 量到的（Windows ARM64）

“不用 NEON”是同一份源码去掉 `LNV_HAS_NEON` 再编一次。

| | MSVC，不用 NEON | MSVC | clang-cl |
|---|---|---|---|
| 矩阵乘矩阵 | 27.6 ns | **13.4 ns** | 6.9 ns（编译器自己把普通写法变成向量，6.3 ns） |
| 矩阵乘向量 | 6.4 ns | **3.9 ns** | 2.6 ns（普通写法 2.5 ns） |
| 重采样 44.1 到 48 kHz，512 帧立体声 | 256 µs | **82 µs** | 90 µs（以前 221 µs） |
| 重采样 96 到 48 kHz，512 帧立体声 | 100 µs | **16 µs** | 14 µs |
| 混 8 路立体声，512 帧 | 12.0 µs | 11.9 µs | 9.7 µs |
| 预乘 512 x 512 | 396 µs | 397 µs | 404 µs |
| 解码 JPEG 1024 x 1024 | 9.5 ms | 9.5 ms | 6.9 ms |
| 解码 PNG 1024 x 1024 | 16.8 ms | 17.0 ms | 16.1 ms |
| 把解好的 1024 x 1024 缩到 256 x 256 | 2.0 ms | 2.0 ms | 1.7 ms |

- **44.1 到 48 kHz 是改出来的**：这种比例走插值的那条内积，上游只写了 SSE，所以在所有 ARM 设备上（安卓、iOS、Mac 也是）以前有没有 NEON 一样慢。512 帧是 10.7 毫秒，一路重采样从占一个核的 2.4% 降到 0.8%。
- **混音不加**：8 路占一个核的 0.1%。
- **预乘、缩放不加**：在工作线程上做，一张图一次；解码照片要的时间是它们的四倍以上。

## 3. 第三方代码

| 代码 | 在 ARM64 上 |
|---|---|
| wuffs（PNG、JPEG、GIF、WebP 都是它，没有 libwebp） | 只在 `__GNUC__` 下用 NEON：安卓、iOS、macOS、Linux 有，MSVC 和 clang-cl 没有。让 clang-cl 装成 GCC 量过：PNG 照片快 6%，界面截图快 26%，JPEG 没有差别。不值得改第三方的代码 |
| dr_flac、dr_mp3 | 有 NEON，MSVC 也认 |
| miniaudio | 有 NEON |
| opus | 没有：我们编的文件里不含 `arm/`、`x86/`，x64 也一样 |
| dav1d | 没有汇编，所有平台都一样（`ARCH_*` 都是 0） |

## 4. 怎么再量一次

```
cmake --preset win-msvc-release
cmake --build --preset win-msvc-release --target bench-vector
build/win-msvc-release/benchmarks/bench-vector --ms 450 photo.jpg photo.png
```

图片要在当前的文件夹里。不用 NEON 的那一份：把 `include/lunivect/config.h` 里 `LNV_HAS_NEON`、`LNV_HAS_SSE2` 两行去掉再编。Windows on ARM 没有机器时，用 `.github/workflows/windows-arm.yml`。
