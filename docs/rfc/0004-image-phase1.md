# RFC-0004: Image 模块 Phase 1 API（PNG 与 JPEG 解码）

- 状态：Accepted（2026-12-03）
- 作者：Claude
- 审查者：负责人按 2026-12-01 的长期决定采纳架构师方案（DECISIONS.md）；非作者技术复核待 T0-REVIEW
- 关联任务 / ADR：T1-IMG-01；ADR-0011（选用 Wuffs）；04-modules（Image 只依赖 Core）

## 动机
Image 是新模块，需要公共头文件 `lunivect/image.h`。它处理不可信输入（AGENTS §4），API 的形状决定了能否"先检查尺寸、再分配"。

## 详细设计
声明见 `include/lunivect/image.h`，要点：

- **输入**：内存中的整个文件（`data`, `size`）。读文件由调用方负责（Core 的 `lnv_fs_read_all` 或映射），Image 不做 IO。
- **`lnv_image_detect`**：按签名判断 PNG/JPEG。
- **`lnv_image_info`**：只读文件头，返回格式、宽高、是否声明了透明（PNG 的颜色类型 4/6 或 `tRNS`；JPEG 没有）。
- **`lnv_image_decode(ctx, data, size, desc, out)`**：
  - 输出固定为 RGBA8，行从上到下，`stride = width * 4`。16 位样本取高字节；灰度与调色板展开。
  - `desc->alpha`：直通（默认）或预乘。预乘公式 `c' = (c * a + 127) / 255`（四舍五入），与 `lnv_image_premultiply_rgba8` 相同。
  - `desc->limits`：最大宽、高、像素数，0 表示默认（16384、16384、64 M 像素）。**先读文件头、比较上限、再用溢出检查计算尺寸并分配**；超限返回 `LNV_ERR_LIMIT_EXCEEDED`，此时没有分配像素内存。解码器申请的工作内存也有上限（每像素 16 字节 + 1 MiB）。
  - 像素缓冲先填为透明黑（JPEG 为不透明黑），解码器没有写到的像素不会带出旧内存内容。
  - 动画 PNG 只解第一帧。不做颜色管理（ICC、gAMA、cHRM），数值按 sRGB 对待。
- **`lnv_image_free`**：用解码时上下文的分配器释放。
- **错误码**：`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_UNSUPPORTED`（不是 PNG/JPEG，或解码器不支持的变体）、`LNV_ERR_INVALID_DATA`（损坏或截断；不返回部分图像）、`LNV_ERR_LIMIT_EXCEEDED`、`LNV_ERR_OUT_OF_MEMORY`。
- **线程**：全部函数可在任意线程调用（解码没有共享状态），适合放进任务系统并行解码；`ctx` 只提供分配器和本线程的错误信息。
- **实现约束**（ADR-0011）：Wuffs 与解码代码在同一翻译单元，所有 Wuffs 函数为 `static`，库不导出 `wuffs_*` 符号。

## 兼容性
新模块与新头文件，不影响现有 API。

## 备选方案
1. **输出格式可选（RGB8、灰度、16 位）**：Phase 1 的唯一使用者是 GPU 纹理上传（RGBA8），多格式只增加测试面；以后按需求加字段（描述结构按 `size` 演进）。
2. **流式/增量解码**：Wuffs 支持，但 Phase 1 的资源都在内存里；渐进显示等需求出现时再开放。
3. **由 Image 读文件**：会把 IO 与平台路径规则带进一个只该做解析的模块。

## 测试计划
- `image.decode`：`tests/image/data` 的 16 个文件（PNG：RGBA/RGB/灰度/灰度+alpha/调色板/4 位调色板/tRNS/隔行/16 位 RGBA 与灰度；JPEG：4:2:0、4:4:4、4:2:2、渐进、灰度、奇数尺寸）的解码结果与参考解码器（Pillow：zlib 与 libjpeg-turbo）的哈希逐像素一致；预乘公式；上限（含文件头声称 100000×100000 时不分配像素内存）；损坏、截断、非图片输入与参数错误；解码器不写像素时输出与旧内存无关。
- `fuzz_image_png`、`fuzz_image_jpeg`（libFuzzer，CI 冒烟 60 秒）与种子语料回放测试。
- C++17 编译（`cpp.headers`、全模块合并编译）；`liblunivect` 导出核对。

## 未决问题
- 颜色管理（ICC）与 HDR/广色域（Phase 2 以后，随 Render2D 的色彩管线）。
- WebP、AVIF、GIF（04-modules 中为可选；Wuffs 有 GIF 与 WebP 解码器，按需加入）。
- 编码（PNG 写出，供截图与 Golden 工具使用）不在 Phase 1。
