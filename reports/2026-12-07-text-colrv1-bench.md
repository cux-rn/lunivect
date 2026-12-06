# T2-TEXT-02 COLRv1 彩色字形光栅化基准报告

- 日期：2026-12-07
- 任务：`T2-TEXT-02`（RFC-0008 §7、ADR-0005 决策 15）
- 基准程序：`benchmarks/text/bench_text_color.c`（`bench-text-color --rounds 7`）
- 环境：Windows 11 x64（10.0.26300），Intel Core i7-14650HX，MSVC 19.44 `win-msvc-release`（`/O2 /DNDEBUG`，`/fp:precise`）
- 字体与语料：Windows 系统 `Segoe UI Emoji`（`seguiemj.ttf`），PoC-T2 全部 51 个 Emoji 语料（45 个 COLRv1 彩色字形 + 6 个双字母国旗单色字形，含 `SRC_IN` 合成字形与 940 层极值字形）
- 平台标注（AGENTS §6）：仅在 Windows 11 x64 上实测；Linux、macOS、Android 均为 **未测量**。

## 实测结果（7 轮中位数，1 轮预热）

| 字号 | 51 字形总耗时（中位数） | 单字形均值 | RFC-0008 §7 目标 | 结果 |
|---:|---:|---:|---:|---|
| 32 px | **7.548 ms** | **0.148 ms**（148.0 µs） | ≤ 0.3 ms | 达标（低于目标 50.7%） |
| 128 px | **65.485 ms** | **1.284 ms**（1284.0 µs） | ≤ 2.5 ms | 达标（低于目标 48.6%） |

## 说明

- 合成器复用 `LnvTextEngine` 上的临时缓冲，且对叶子填充（纯色与渐变）在 FreeType `FT_Outline_Render` 的 span 回调中直接着色叠加，稳态光栅化无额外堆分配（已由 `text.color_colrv1_and_reference` 追踪分配器验证）。
- 相比 PoC-T2 基线（32 px 202.5 µs、128 px 2058.8 µs），实现分别提速 27% 与 38%。
