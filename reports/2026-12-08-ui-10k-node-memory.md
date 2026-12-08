# T2-UI-01 一万节点 UI 树内存占用与稳态样式切换基准报告

- 日期：2026-12-08
- 任务：`T2-UI-01`（PR #83、PR #84，RFC-0011 §4.3 / §8 / §14，`docs/performance/01-budget.md`）
- 基准程序：`benchmarks/ui/bench_ui_memory.c`（`bench-ui-memory --nodes 10000`）
- 环境：Windows 11 x64（10.0.26300），Intel Core i7-14650HX，MSVC 19.44 `win-msvc-release`（`/O2 /DNDEBUG`）
- 平台标注（AGENTS §6）：仅在 Windows 11 x64 上通过 Core 计数分配器实测；Linux、macOS、Android 均为 **未测量**（其中 `bench.ui_memory` 冒烟随 CI 在各平台执行）。

## 基准树配置

- 10,000 个混合节点：200 个 `Column`，每个包含 1 个 `Row` 与 48 个叶子（24 个 `Text` + 24 个 `Button`，其中半数 `Button` 挂载样式类 `"primary"`）。
- 主题：内置 Default Light（`LNV_BUILTIN_THEME_LIGHT`、`LNV_DENSITY_REGULAR`）。
- 根节点可继承属性：在 `Root` 上设置 `fontSize = 15.0`、`foreground = #181C24FF`、`fontFamily = "Inter"`、`lang = "zh-CN"`、`direction = ltr`，随后调用 `lnv_ui_update()` 完成样式解析与缓存刷新。
- 统计口径：Core 计数分配器追踪的 `LnvContext` 堆活跃字节数（不含控件自定义实例状态与文本排版缓存；按节点创建前后的净增字节除以 10,000 计算均值，同时记录整棵 UI 的总活跃字节与峰值字节）。

## 实测结果

| 场景 | 节点数 | 整树总活跃字节 | 10,000 节点净增字节 | 平均字节/节点 | 峰值活跃字节 | 预算目标 | 结果 |
|---|---:|---:|---:|---:|---:|---:|---|
| `themed_builtin_light`（内置主题，无本地属性） | 10,000 | 2,525,088 B（2.41 MiB） | 2,417,076 B | **241.71 B** | 2,525,088 B | ≤ 512 B | 达标（低于目标 52.8%） |
| `themed_20pct_local`（同上 + 20% 叶子设本地 `width`） | 10,000 | 2,813,088 B（2.68 MiB） | 2,705,076 B | **270.51 B** | 2,813,088 B | ≤ 512 B | 达标（低于目标 47.2%） |

## 稳态零堆分配验证

- `ui.style.transitions_reduced_motion_and_zero_alloc`（计数分配器）：标量 + 实心画刷状态过渡，预热后 5 轮完整状态开关过渡循环，**0 次 `alloc`、0 次 `realloc`**。
- `ui.style.gradient_brush_state_zero_alloc`（计数分配器）：基础规则为 3 停靠点线性渐变画刷、状态规则为 3 停靠点径向渐变画刷，预热后 10 轮来回状态切换，**0 次 `alloc`、0 次 `realloc`**（切换仅替换借用的不可变 `LnvUiStyleSet_` 指针，不复制渐变停靠点）。

## 存储结构摘要

- 节点固定结构 `LnvUiNode_` 含拓扑句柄、状态位、热布局字段缓存 `layout_cache`（宽/高/最小/最大/外边距/对齐/可见性/方向/标志）与热继承缓存 `inherit_cache`（前景色/字号/字体族驻留 ID/语言驻留 ID/字重/字形）。
- 节点稀疏数组 `own_props` 仅存储 `LOCAL`/`BINDING`（单槽带来源标记与写入序号，惰性初始容量 2；未设本地/绑定值的节点为 `NULL`）。
- 样式值零拷贝：按 `(theme_id, registry_version, class_slot, sorted style_classes[], states)` 缓存指针稳定的 `LnvUiStyleSet_`，直接引用编译后主题中的不可变值。
- 继承值零复制：取值沿祖先链查找；热继承属性由自顶向下遍历更新到节点固定字段。
- 动画值零节点占用：动画当前值与 `FILL_FORWARDS` 保持值全部位于 `ui->anim_slots` 池中，节点仅存 `anim_count`。
