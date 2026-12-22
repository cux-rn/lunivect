# 交接：T5-PERF-04 与 T5-PERF-05（Linux GNU ld map 归因、strip 体积与 main 基线差值对比）

- **日期**：2026-12-22
- **分支**：`neon/T5-PERF-04-05-linux-map-and-diff`（基于 `main` `54c9251a4`）
- **状态**：`done (local verification; awaiting PR slot)`

## 变更范围

1. **Linux GNU `ld` map 归因与 `strip` 统计（`T5-PERF-04`）**：
   - 新增 `tools/bench/ld_map_size_breakdown.py` 与单测 `tools/bench/test_ld_map_size_breakdown.py`：解析 `-Wl,-Map=lunivect.map`（支持单行与换行折叠的输入节），按归档/目标文件路径精确归因 `.text` / `.rodata` / `.data` / `.bss`，忽略 `.debug_*`；`--strip` 在临时副本上执行 `strip --strip-unneeded` 报告 strip 后体积（绝不改动原二进制）。
   - 修复 `tools/bench/map_size_breakdown.py`：当 `lunivect.dll` 直接链接自身 `.obj`（MSVC `/MAP` 剥离了目录前缀）时，按符号名/文件名归类至真实 `Lunivect::*` / `GPU` 模块，不再误归入 `Example Entry (hello-quad)`。
2. **与 `main` 基线的差值对比（`T5-PERF-05`）**：
   - 新增 `tools/bench/size_diff.py` 与单测 `tools/bench/test_size_diff.py`：兼容 Linux（`ld-map` / `nm`）与 Windows（`dual_backend`）JSON，输出文件体积、strip 体积、各节及 top-N 模块变更的 Markdown 表与 JSON。
   - 更新 `.github/workflows/perf-size.yml`：Linux 改用 `-Wl,-Map=lunivect.map` + `ld_map_size_breakdown.py --strip`；Linux / Windows 均新增 `actions: read` + `gh run download` 下载最新成功的 `main` 基线制品并运行 `size_diff.py`（全部 `continue-on-error: true`，只报告不阻断；**改了 workflow，合并须由审查者手动执行**）。

## 实测结果

- **Python 单测**：`python -m unittest tools/bench/test_ld_map_size_breakdown.py tools/bench/test_size_diff.py tools/bench/test_map_size_breakdown.py tools/bench/test_nm_size_breakdown.py` **11/11 OK**（0.060s）。
- **Windows MSVC `minimal-window` `/MAP` 回归核对**：`Example Entry (hello-quad)` 由 `514.0 KiB` 降至 `41.7 KiB`，正确还原出 `GPU: Vulkan 141.8 KiB`、`GPU: D3D11 + RHI Core 182.4 KiB`、`Lunivect::Platform 134.7 KiB`、`Lunivect::Core 83.7 KiB`、`Lunivect::Text 10.3 KiB`、`Lunivect::App 3.0 KiB`。
- **WSL Ubuntu 24.04 真实 `liblunivect.so`（`minimal-window` Release）**：
  - 未 strip：**`3.90 MiB` (`4,084,552 B`)**；`strip --strip-unneeded`：**`3.38 MiB` (`3,539,200 B`)**；
  - `.text` `2517.4 KiB` + `.rodata` `825.9 KiB` + `.data` `98.8 KiB` = `3442.1 KiB`（与 strip 后 `3456.2 KiB` 吻合至 0.4%）；
  - **`CRT / OS / Linker` 仅 `13.7 KiB`**（此前 `nm` 为 `902.1 KiB` 未归类），真实还原 **`SDL3 = 2242.1 KiB`**（含隐藏符号与 `.rodata`）、`GPU: Vulkan 275.7 KiB`、`GPU: GLES3 105.7 KiB`、`GPU: RHI Core 108.6 KiB`、`Lunivect::Platform 241.4 KiB`、`Lunivect::Core 356.1 KiB`。
- **已知一次性迁移差异**：本 PR 合并前，`size_diff.py` 把 Linux `ld-map` 与 `main` 上旧的 `nm` JSON 对比时会显示一次性的归因切换（如 `Other / CRT / Unclassified -902.1 KiB`、`SDL3 +1043.7 KiB`）；合并后 `main` 基线即切至 `ld-map` 并带 `stripped_bytes`。
- **未在本 PR 实现**：macOS 体积统计与空闲 CPU/GPU / 冷启动 CI 测量（`T5-PERF-05` 后续项）。
