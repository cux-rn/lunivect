# ADR-0011: 图片解码采用 Wuffs，不用 stb_image

- 状态：**Accepted**（2026-12-03；负责人 2026-12-01 的长期决定采纳架构师推荐，非作者复核待 T0-REVIEW）
- 日期：2026-12-03
- 提出：Claude（T1-IMG-01）

## 背景
Image 模块要解码不可信的 PNG 与 JPEG（04-modules、AGENTS §4"不可信输入"）。14-dependencies 列了两个候选：stb_image 与 Wuffs，负责人同意下载两者比较后只入库一个（DECISIONS 2026-12-03）。任务书的验收要求"测试集解码结果与参考解码器逐像素一致"。

## 比较（2026-12-03 实测，开发机 Windows 11 x64）
- 版本：stb_image v2.34（nothings/stb 主干 6b5799ba，2026-11-19）；Wuffs v0.4.0-alpha.12（google/wuffs 7f70dda9，单文件 `release/c/wuffs-v0.4.c`）。两个提交都与 GitHub API 核对过。
- 语料：37 个文件。17 个用 Pillow 生成（RGBA/RGB/灰度/灰度+alpha/调色板/4 位调色板/tRNS、大图、JPEG 4:2:0/4:4:4/4:2:2/渐进/灰度/奇数尺寸），20 个取自 Wuffs 的测试数据（隔行 PNG、各种 JPEG 子采样、截断文件）。
- 参考解码器：Pillow 10.4（PNG 用 zlib，JPEG 用 libjpeg-turbo 默认设置），统一转 RGBA8。
- 只编入 PNG 与 JPEG：stb 用 `STBI_ONLY_PNG`/`STBI_ONLY_JPEG`；Wuffs 用 `WUFFS_CONFIG__MODULES` 选 BASE、ADLER32、CRC32、DEFLATE、ZLIB、PNG、JPEG。

| 项目 | stb_image | Wuffs |
|---|---|---|
| PNG 正确性（19 个可解码文件） | 全部逐像素一致 | 全部逐像素一致 |
| JPEG 正确性（16 个可解码文件） | **全部不一致**：典型最大差 3/255；4:2:2 q75 最大差 121，渐进 JPEG 最大差 32–35 | **全部逐像素一致**（与 libjpeg-turbo） |
| 截断文件（2 个） | 报错 | 报错 |
| 速度，MSVC /O2（SSE2） | JPEG 快约 30–40%；PNG 慢 15–60% | PNG 快；JPEG 慢 |
| 速度，clang-cl -O2（Wuffs 运行时选 SIMD） | 2048×1536 PNG 49 ms，JPEG 4:2:0 12.6 ms | PNG 32 ms，JPEG 4:2:0 12.2 ms，harvesters.jpeg 5.5 ms（stb 7.5 ms） |
| 体积增量（x64 可执行文件，只含 PNG+JPEG） | MSVC +70 KB；clang-cl +88 KB | MSVC +203 KB；clang-cl +253 KB |
| 内存安全 | 手写 C；历史上有越界读写，例如 GitHub Security Lab 2023 年报告的 GHSL-2023-145 一批（CVE-2023-45661 为 GIF 路径的越界读，同批还有 CVE-2023-45662、-45663 等） | 由 Wuffs 语言生成，边界检查与算术溢出在编译期证明（Wuffs 的设计目标）；上游仓库自带 fuzz 目标（`fuzz/`） |
| 许可证 | MIT 或公共领域 | Apache-2.0 或 MIT（二选一） |
| 成熟度 | 稳定，维护慢 | 0.4 仍标 alpha（API 可能变化） |

## 决策
1. Image 模块用 **Wuffs v0.4.0-alpha.12** 解码 PNG 与 JPEG，按 **MIT** 使用（与 ADR-0009 一致）。入库 `third_party/wuffs/`：单文件 C 版本与许可证文件，不改动上游代码（`deps.py` 校验）。
2. Wuffs 与 Lunivect 的解码代码编在**同一个翻译单元**里，并定义 `WUFFS_CONFIG__STATIC_FUNCTIONS`：库不导出任何 `wuffs_*` 符号，宿主程序自己再链接另一版 Wuffs 也不会冲突。
3. 不入库 stb_image。

## 理由
- 只有 Wuffs 满足"与参考解码器逐像素一致"的验收（JPEG）。
- 不可信输入：Wuffs 的边界安全由语言保证，而不是靠 fuzz 找漏洞；stb_image 有反复出现的越界问题。
- 速度：用 Clang 构建（Linux、Android、clang-cl）时 Wuffs 的 PNG 明显更快、JPEG 持平或更快；只有 MSVC（无法按函数启用 AVX2）下 JPEG 慢约 30–40%。

## 后果
- 体积比 stb_image 多约 130–170 KB（x64）。Image 是可选模块，不在"3 MB 基础程序"的预算表里（01-budget §3）；用到图片的程序计入这部分。
- Wuffs 0.4 是 alpha：升级到新版本要走 `deps.py import` 的独立 PR，并重跑本 ADR 的比较语料与 Image 测试。
- 颜色管理（ICC、gAMA、cHRM）不在 Wuffs 的 PNG/JPEG 解码里，Phase 1 输出文件里的原始值（作为 sRGB 处理），见 RFC-0004。
- MSVC 下 JPEG 解码比 stb 慢；如果基准（BENCH-01）显示是瓶颈，再评估 Wuffs 的 MSVC SIMD 选项。

## 验证
- 比较用的程序与语料在 T1-IMG-01 的工作目录里生成（不入库）；结论里的数字来自上表的实测。
- Image 模块的测试：自带的测试图（Lunivect 自己生成）解码结果与 Pillow 的参考哈希逐像素一致；超限图片返回 `LNV_ERR_LIMIT_EXCEEDED`；`fuzz_image_png`/`fuzz_image_jpeg` 在 CI 冒烟。
- 来源：GHSL-2023-145 / CVE-2023-45661，<https://nvd.nist.gov/vuln/detail/CVE-2023-45661>。
