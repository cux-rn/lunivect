# T5-UI-scan-tree-table — 2026-12-23

- 分支：`neon/T5-UI-scan-tree-table`（基于 `origin/main` `efc7e681b`，仅推送分支，不开 PR）
- 依据：`58-rfc-vs-code.md`（Round 083）

## 已修复范围

- **N1（TreeView / TableView 裁剪与表头保护）**
  - `src/ui/ui_draw.c`：为 `LNV_WIDGET_TREE_VIEW` / `LNV_WIDGET_TABLE_VIEW` 增加隐式裁剪；绘制 `TABLE_VIEW` 子节点前再压入“表头以下”裁剪框（`lnv_w_table_view_header_height_`）。
  - `src/ui/ui_events.c`：命中测试同步隐式裁剪与表头区域跳过子节点（仅改动 7 行以减小与 PR `#427` 的冲突面）。
  - `metadata/themes/{light,dark,high_contrast}.json`：为 `TreeView` 与 `TableView` 增加 `clip: true` 并经 `tools/metagen/metagen.py --out .` 重新生成 55 个派生文件。
- **N2 / N3（横向滚轮方向与边界透传）**
  - `src/ui/widgets/widget_list_view.c`、`widget_tab_view.c`：横向滚轮方向统一为 `+wheel_x`（纵向保持 `-wheel_y`）。
  - `widget_list_view.c`、`widget_tab_view.c`、`widget_text_area.c`、`widget_tree_view.c`、`widget_table_view.c`、`widget_property_grid.c`：仅在偏移实际变化时消费滚轮并返回 `true`，到头或内容放得下时返回 `false` 交给外层 `ScrollView`。
  - `TreeView` / `TableView` / `PropertyGrid` 滚轮路径先将当前偏移钳位至 `[0, max]` 再计算增量，避免外部直接写入越界 `scrollOffset` 时被钳位动作误判为已滚动而吞事件。
- **#3 / #16（滚轮支持）**
  - `TreeView`、`PropertyGrid` 增加纵向滚轮（48 DIP/格）。
  - `TableView` 增加横向滚轮（`+wheel_x * 48 DIP/格`）。
- **N4（共用滚动条）**
  - 将 `ListView` 滚动条几何、绘制、命中与拖动逻辑抽取到 `src/ui/widgets/widget_common.{h,c}`（`lnv_w_sb_*`），供 `ListView`、`TreeView`、`TableView` 复用。
  - `TreeView` 纵向与 `TableView` 纵/横向滚动条通过 `lnv_w_tree_view_post_draw_` / `lnv_w_table_view_post_draw_` 绘制在委托行之上并内缩 1 DIP 以保留外边框；遵循 `scrollBarVisibility`（`auto` / `always` / `never`）。
- **#11 / #5 / #13 / #14（滚动事件、排序与语义）**
  - `TreeView` / `TableView` 统一滚动 setter，变化时派发带 `LnvScrollEventArgs` 的 `LNV_UI_EVENT_SCROLL`；更新 `metadata/widgets/{TreeView,TableView}.json` 的 `onScroll.args` 与文档说明（仅滚动操作触发，直接写属性不触发）。
  - `TreeView` / `TableView` / `PropertyGrid` 实现 `scroll_v_percent`（表含 `scroll_h_percent`）与 `LNV_SEM_ACTION_SCROLL`。
  - `TableView` `lnv_table_view_request_sort` 允许 `dir == LNV_SORT_NONE` 进入 `sort_pending = true`，使匹配 `sort_epoch` 的 `commit_sort` 返回 `committed = true`。
  - `TreeView` 树项声明 `LNV_SEM_ACTION_CLICK`、`LNV_SEM_STATE_FOCUSABLE`（主选中且树获焦时置 `FOCUSED`），并实现 `LNV_SEM_ACTION_SCROLL_INTO_VIEW`。
  - `TableView` 行 `LNV_SEM_STATE_FOCUSED` 受 `(n->states & LNV_STATE_FOCUSED) != 0u` 约束，并补 `semantic_hit_test_sub_id`（表头返回 `0u`）。
- **#12 / #17（PropertyGrid 语义子项与描述栏高度一致）**
  - `widget_property_grid.c` 统一 `LNV_WPG_DESC_H 46.0f`（替换原 `44.0f` 与 6 处 `46.0f`）。
  - 补全 `PropertyGrid` 语义虚拟子项回调（分组行展开/折叠、属性行显示名与 `value_text`、`SELECT`/`FOCUS`、可写布尔/枚举 `CLICK`、焦点子项与命中测试）。`value_text` 借用状态内的 `sem_val_buf[128]`，零每帧分配。

## 修复前失败回归记录（`lnv_ui_tests --filter ui.pro.scan_`）

- `ui.pro.scan_n1_tree_table_clip_and_header_hit`：main 上失败（`clip` 非 `true`；`TreeView` 上/下越界命中子项；`TableView` 表头 `y=51..79` 命中单元格而非表格）。
- `ui.pro.scan_wheel_dir_and_passthrough`：main 上失败（`TreeView`/`PropertyGrid` 纵滚无效、`TableView` 横滚无效、`ListView` 横滚方向反、边界未透传）。
- `ui.pro.scan_n4_tree_table_scrollbars`：main 上失败（`TreeView`/`TableView` 拖动滚动条偏移无变化）。
- `ui.pro.scan_tree_table_scroll_events_and_semantics`：main 上失败（`onScroll` 为 0、`SCROLL` 动作返回 `-4`、`TreeItem` 缺 `CLICK`/`FOCUSABLE`/`SCROLL_INTO_VIEW`、`commit_sort(NONE)` 返回 `false`、失焦行仍带 `FOCUSED`、表行语义命中测试失败）。
- `ui.pro.scan_property_grid_semantics_and_desc_h`：main 上失败（`End` 多滚 2 DIP、语义子项数为 0、语义焦点未随 `Down` 改变）。

## 验证结果（Windows Clang 21.1.0 Debug）

- `lnv_ui_tests`（全量）：`220 tests, 0 failed`（含全部 6 项 `ui.pro.scan_*` 回归与离屏像素断言）。
- 离屏 GPU 截图人工核查（`LNV_SCAN_SHOT_DIR`，合成字体）：`tt_light.png`（600x380）、`tt_dark.png`（600x380）、`tt_150.png`（900x570）、`tt_rtl.png`（600x380）；无越界行绘制，表头无遮挡，滚动条与外边框清晰。
- `python tools/checks/check_abi.py --check`：通过（`719 baseline functions, 1071 baseline constants, 318 experimental types`）。
- `python tools/checks/check_repo.py`：通过（`Repository checks passed.`）。

## 未测范围

- 未在 Linux / macOS / Android、ASan / TSan / UBSan 上测试（受资源与本机平台限制）。
- 未在真实 UIA 客户端验证（N5 不在本轮范围）。
- 已知交叠提示：`src/ui/widgets/widget_tab_view.c`（N2/N3）与 `widget_text_area.c`（N3）在 Branch 2 中亦有改动，合并时请留意。
