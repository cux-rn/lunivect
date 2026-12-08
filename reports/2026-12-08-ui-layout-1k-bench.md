# T2-UI-01 千节点布局重排与千行滚动帧基准报告

- 日期：2026-12-08
- 任务：`T2-UI-01`（PR #85，RFC-0011 §5 / §6.2，`docs/performance/01-budget.md`）
- 基准程序：`benchmarks/ui/bench_ui_layout.c`（`bench-ui-layout --warmup 20 --frames 500`）
- 环境：Windows 11 x64（10.0.26300），Intel Core i7-14650HX，MSVC 19.44 `win-msvc-release`（`/O2 /DNDEBUG`）
- 平台标注（AGENTS §6）：仅在 Windows 11 x64 上通过 `lnv_time_now_ns()` 与 Core 计数分配器实测；Linux、macOS、Android 与 R2 级低配真机均为 **未测量**（`bench.ui_layout` 冒烟随 CI 在各平台执行）。

## 基准场景配置

1. **`full_relayout_1000`（1,000 节点全量重排）**：
   - 拓扑：`Root → Column` 下含 100 组混合容器（75 个 `Row` 与 25 个 3 列 `Grid`：`80 dp / 1* / 2*`，设 `gap`/`columnGap`），每组下挂 9 个带固定或 `fill` 宽高的 `Stack` 子节点，总计 1,000 个节点，视口缩放 `1.5×` DPI。
   - 测量方法：预热 20 帧后，连续 500 帧交替改变视口宽度（`1280 ↔ 1304 DIP`），强制触发完整 `measure → arrange` 两遍重排，统计 `lnv_ui_begin_frame + lnv_ui_update` 单帧耗时与稳态堆分配次数。
2. **`scroll_frame_1000`（1,000 行列表滚动单帧重排）**：
   - 拓扑：对照 `01-budget` R-04 基础程序清单，`Root → ScrollView → Column` 下挂 1,000 行固定高度 `32 dp` 的 `Stack`（总计 1,003 个节点），视口 `1280×720 DIP @ 1.5×`。
   - 测量方法：预热 20 帧后，连续 500 帧每帧调用 `lnv_scroll_view_scroll_to(..., false)` 改变垂直滚动偏移并执行 `lnv_ui_begin_frame + lnv_ui_update`，统计单帧耗时与稳态堆分配次数。

## 实测结果（Windows Release，500 帧）

| 场景 | 节点数 | Mean | P50 | P95 | P99 | Min | Max | 稳态分配 (`alloc`/`realloc`/`free`) | 预算目标 (`01-budget`) | 结果 |
|---|---:|---:|---:|---:|---:|---:|---:|---|---:|---|
| `full_relayout_1000` | 1,000 | 0.2370 ms | **0.2295 ms** | 0.2651 ms | 0.3304 ms | 0.2195 ms | 0.4457 ms | `0 / 0 / 0` | ≤ 2.0 ms | 达标（P50 约为预算 11.5%） |
| `scroll_frame_1000` | 1,003 | 0.1038 ms | **0.1007 ms** | 0.1131 ms | 0.1332 ms | 0.0948 ms | 0.2975 ms | `0 / 0 / 0` | ≤ 2.0 ms | 达标（P50 约为预算 5.0%） |

## 备注与后续优化空间

- 以上数据基于无真实文本排版（`Text` 控件待 T2-UI-02）的纯布局容器树，且在桌面旗舰 CPU（i7-14650HX）上测得；引入真实 `Text` 测量与在 R2 级设备上运行时耗时会上升，需在 T2-UI-02 / T2-BENCH-02 补测。
- 布局容器改用 UI 自有的只增不减暂存栈（`layout_flex_scratch`、`layout_grid_tracks`、`layout_grid_cells`，按位标记/回退），已消除超过 64 子项/32 轨道时的每帧堆分配与 256 层深嵌套栈溢出风险（`ui.layout.scroll_1000_zero_alloc_deep_256_and_oom` 在 ASan 下通过）。
- PR #85 审查意见记录的后续非阻塞优化（排列阶段跳过未脏且槽矩形未变的子树、`padding`/`borderThickness` 入热字段、`shared_group` 避免每帧重测全部 `Grid`）已排入后续 PR，落地后滚动帧耗时还可进一步下降。
