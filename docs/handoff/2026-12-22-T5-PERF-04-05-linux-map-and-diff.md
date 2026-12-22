# 交接：T5-PERF-04 与 T5-PERF-05（Linux GNU ld map 归因、strip 体积与 main 基线差值对比）

- **日期**：2026-12-22
- **分支**：`neon/T5-PERF-04-05-linux-map-and-diff`（基于 `main` `54c9251a4`）
- **状态**：`in progress`（PR #404，第 059 轮审查问题已修复并本地验证，待 CI 与复审）

## 变更范围

1. **Linux GNU `ld` map 归因与 `strip` 统计（`T5-PERF-04`）**：
   - 新增 `tools/bench/ld_map_size_breakdown.py`（`attribution_version = 2`）与单测 `tools/bench/test_ld_map_size_breakdown.py`：
     - 解析 `-Wl,-Map=lunivect.map`（支持单行与换行折叠的输出/输入节及 `*fill*`），按 `min(size, next_addr - addr)`（含 `*fill*` 与输出节末尾）计算每项有效大小，避免 GNU `ld` 合并字符串/常量池导致重复计算。
     - `section_totals` 严格取自输出节头；归因之和加 `fill_by_bucket` 与输出节头不等时直接抛出 `ValueError`；合并池单独归入 `Merged Strings / Constants Pool`，`.eh_frame*` / `.gcc_except_table` 归入 `Unwind / Exception Tables`；Markdown 汇总表显示 `other` 与 `Fill` 列。
     - 启用 `--binary`（默认运行 `nm -S --defined-only`）时，精确提取 `lnv_shader_*` 符号并按地址范围从所属模块扣除、归入 `Built-in Shaders`（`src/ext/model_import/` 归入 `Lunivect::ModelImport`）。
     - `--strip` 在临时副本上执行 `strip --strip-unneeded` 报告 strip 后体积（绝不改动原二进制）。
   - 修复 `tools/bench/map_size_breakdown.py`（`source = "msvc-map"`, `attribution_version = 2`）：扫描 `src/**` 建立“源文件 basename → 模块目录”精确查找表（仅 `path.c` 跨 `core`/`render2d` 重名，按符号前缀 `lnv_r2d_`/`r2d_` 区分），彻底消除符号前缀猜测造成的错归。
2. **与 `main` 基线的差值对比（`T5-PERF-05`）**：
   - 新增 `tools/bench/size_diff.py` 与单测 `tools/bench/test_size_diff.py`：缺失 JSON 时警告跳过并写入摘要；两边 `source` 或 `attribution_version` 不同时跳过模块明细表并注明原因；表头输出 `baseline_commit` / `current_commit`；含 `other` 节。
   - 更新 `.github/workflows/perf-size.yml`：Linux 改用 `-Wl,-Map=lunivect.map` + `ld_map_size_breakdown.py --strip`；基线查询使用 `--workflow perf-size.yml --limit 20 --json databaseId,event` 并排除 `pull_request`（保留 `push`/`workflow_dispatch`）；Windows 对空输出做 `$null` 防护；将“下载基线（带 `GH_TOKEN`）”与“运行 `size_diff.py`（无 `GH_TOKEN`）”拆成两步（全部 `continue-on-error: true`，**改了 workflow，合并须由审查者手动执行**）。
   - 同步更新 `docs/performance/01-budget.md` §3.1 与 `TASKS.md`（登记后续任务 `T5-PERF-06`：Linux `-ffunction-sections -fdata-sections` + `--gc-sections` 函数级裁剪与 macOS/Android 评估）。

## 实测结果（第 059 轮修复后）

- **Python 单测**：`python -m unittest tools/bench/test_ld_map_size_breakdown.py tools/bench/test_map_size_breakdown.py tools/bench/test_size_diff.py tools/bench/test_nm_size_breakdown.py -v` **16/16 OK**（0.126s；含合并节真实片段、头/归因不符报错、`nm -S` 着色器扣除、`src/**` 精确目录查找、缺失文件跳过与归因版本不一致跳过模块表）；`perf-size.yml` 通过 `yaml.safe_load` 校验。
- **Windows MSVC `minimal-window` `/MAP`（`all-safe/lunivect.dll`，`2,114,048 B`）**：
  - `SDL3 = 1,154.0 KiB`、`GPU: Vulkan = 142.2 KiB`、`GPU: D3D11 + RHI Core = 134.6 KiB`、`GPU: D3D12 = 104.4 KiB`、`Lunivect::Platform = 166.0 KiB`、`Lunivect::Core = 89.4 KiB`、`CRT / OS / Linker = 9.0 KiB`；
  - `Lunivect::Text = 0`、`Lunivect::App = 0`、`Example Entry (hello-quad) = 0`。
- **WSL Ubuntu 24.04 真实 `liblunivect.so`（`minimal-window` Release，`4,084,552 B`，strip 后 `3,539,200 B`）**：
  - 输出节头（与 `readelf -S` 零字节误差）：`.text = 2,579,818 B`、`.rodata + unwind = 641,446 B`、`.data = 102,668 B`、`.bss = 31,241 B`、`other = 203,217 B`；
  - 填充 `fill_by_bucket`：`text = 2,012 B`、`rdata = 808 B`、`data = 1,501 B`、`bss = 530 B`；
  - 主要归因：`SDL3`（`.text` `1,890,364` + `.rodata` `51,086`）、`GPU: Vulkan`（`221,435` + `1,241`）、`GPU: GLES3`（`87,979` + `1,509`）、`GPU: RHI Core`（`76,781` + `1,973`）、`Lunivect::Platform`（`190,900` + `2,533`）、`Lunivect::Core`（`96,472` + `1,804`）、`Merged Strings / Constants Pool`（`184,620 B`）、`Unwind / Exception Tables`（`395,872 B`）、`CRT / OS / Linker`（`.text` `13,875` + `other` `203,217`）；
  - `.text + .rodata + .data + other = 3,527,149 B`（与 strip 后 `3,539,200 B` 相差 `12,051 B` ELF 头/节表开销）。
- **未在本 PR 实现**：macOS 体积统计与空闲 CPU/GPU / 冷启动 CI 测量（`T5-PERF-05` 后续项）；Linux 函数级裁剪（已登记 `T5-PERF-06`）；未在本地 Linux `typical-ui`/`full-features` 上端到端复跑 `nm -S`（由本 PR CI `perf-size.yml` 实测）。
