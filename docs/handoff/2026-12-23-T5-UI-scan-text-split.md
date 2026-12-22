# T5-UI-scan-text-split — 2026-12-23

- 分支：`neon/T5-UI-scan-text-split`（基于 `origin/main` `efc7e681b`，仅推送分支，不开 PR）
- 依据：`58-rfc-vs-code.md`（Round 083）

## 已修复范围

- **#1（TextArea 滚动事件与统一滚动函数）**
  - `src/ui/widgets/widget_text_area.c`：新增 `lnv_wta_scroll_to_`，统一钳位与新旧值比较，仅在偏移实际变化时派发带 `LnvScrollEventArgs` 的 `LNV_UI_EVENT_SCROLL`；接入滚轮（无变化返回 `false` 透传）、`lnv_text_area_scroll_to_line`、`lnv_wta_ensure_caret_visible_`（覆盖 `Ctrl+Home`/`Ctrl+End`/`PageUp`/`PageDown` 等键盘滚动）与拖选滚动（定时器与移动）。
  - 更新 `metadata/widgets/TextArea.json`、`ScrollView.json` 中 `onScroll.args` 为 `"LnvScrollEventArgs"` 并说明仅滚动操作触发、直接写属性不触发。
- **#4（TextArea 语义名、SET_VALUE 与滚动百分比）**
  - `src/ui/ui_semantics.c`：默认名字推导排除 `LNV_ROLE_TEXT_AREA`；非只读 `TEXT_AREA` 声明 `LNV_SEM_ACTION_SET_VALUE`。
  - `src/ui/widgets/widget_text_area.c`：`lnv_wta_sem_info_` 填充 `scroll_v_percent`/`scroll_v_view_percent` 及 `LNV_SEM_ACTION_SCROLL`；新增 `lnv_wta_sem_action_` 实现 `SET_VALUE`（调用 `lnv_text_area_set_text`，只读返回 `LNV_ERR_PRECONDITION`）与 `SCROLL`。
- **#9 / #10（SplitView 折叠溢出与双击 RESIZE）**
  - `src/ui/widgets/widget_split_view.c`：`arrange_` 活跃窗格计数改为 `if (!panes[i].collapsed || panes[i].collapsible) active_panes++;`，与 `measure` 一致，折叠后分隔条完整留在容器内。
  - 双击折叠/复位时记录 `pending_dblclick_*`，在下一次布局得到新尺寸后派发一次 `LNV_UI_EVENT_RESIZE` 并通知语义值变更；同步更新 `metadata/widgets/SplitView.json`。
- **#15（TabView RTL 图标与关闭按钮重叠）**
  - `src/ui/widgets/widget_tab_view.c`：`LnvUiTabSlot_` 记录 `icon_rect`，RTL 时图标位于 `tr.x + tr.w - PAD_X - ICON_SZ`，文字右边界相应内缩；新增测试钩子 `lnv_wtab_tab_rects_for_test_`。
- **#2 / N6（语义动作掩码与 RichText 焦点）**
  - `src/ui/widgets/widget_spin_box.c`、`widget_combo_box.c`：`actions =` 改为 `actions |=`，保留 `FOCUS` 与 `SCROLL_INTO_VIEW`。
  - `src/ui/widgets/widget_rich_text.c`：`semantic_action` 对 `sub_id == 0u` 返回 `LNV_ERR_UNSUPPORTED`，交由核心通用路径处理 `FOCUS`/`SCROLL_INTO_VIEW`。
- **N7（ScrollView scroll_to 触发 onScroll）**
  - `src/ui/ui_layout.c`：`lnv_scroll_view_scroll_to`（非动画立即跳转）在偏移变化时派发带 `LnvScrollEventArgs` 的 `LNV_UI_EVENT_SCROLL`；直接写 `scrollOffset` 属性不触发。
  - `src/ui/ui_events.c`：移除 `lnv_uiev_try_wheel_scroll_` 中的重复派发（`LNV_UNUSED` 消除 3 个未用参数警告）。
- **#7（删除 Toast 三个未读元数据属性）**
  - `metadata/widgets/Toast.json`：删除 `severity`、`durationMs`、`dismissible`（仅保留 `placement`、`maxVisible`）；移除 `src/ui/ui_registry.c` 中已不存在的 `durationMs`/`severity` 映射与 `tests/ui/widgets/test_widgets_basic.c` 中对应的 `LNV_PROP_SEVERITY` 断言。经 `metagen.py` 与 `api_reference.py` 重新生成派生文件。

## 修复前失败回归记录（`lnv_ui_tests --filter ui.pro.scan_ts_`）

- `ui.pro.scan_ts_text_area_scroll_and_semantics`：main 上失败（`name` 等于正文、`SET_VALUE` 返回 `-4`、滚轮 `args` 为 `NULL`、重复 `scroll_to_line` 仍发事件、`scroll_v_percent < 0`、`Ctrl+End` 无事件）。
- `ui.pro.scan_ts_split_view_collapse_and_dblclick`：main 上失败（折叠第 0/1 窗格溢出容器、双击无 `RESIZE` 事件）。
- `ui.pro.scan_ts_actions_scrollto_and_toast`：main 上失败（`SpinBox`/`ComboBox` 缺 `FOCUS`/`SCROLL_INTO_VIEW`、`RichText` `FOCUS` 返回 `-3`、`lnv_scroll_view_scroll_to` 无 `onScroll`、`Toast` 接受 `dismissible` 属性）。

## 验证结果（Windows Clang 21.1.0 Debug）

- `lnv_ui_tests`（全量）：`217 tests, 0 failed`（后新增 `ui.pro.scan_ts_tab_rtl_offscreen` 截图测试并重跑 `--filter ui.pro.scan_ts_`：`4 tests, 0 failed`）。
- 离屏 GPU 截图人工核查：`tab_rtl.png`（360x90，合成字体）：RTL 下 `[× General ▦] [× Settings ◎]` 图标、文字与关闭按钮无重叠。
- `python tools/checks/check_abi.py --check`：通过（`719 baseline functions, 1071 baseline constants, 318 experimental types`）。
- `python tools/checks/check_repo.py`：通过（`Repository checks passed.`）。

## 未测范围

- 未在 Linux / macOS / Android、ASan / TSan / UBSan 上测试。
- `SplitView` 垂直与 RTL 折叠尚未单独加像素截图；`lnv_scroll_view_scroll_to(..., animate=true)` 动画结束时的 `onScroll` 未在本切片改动。
