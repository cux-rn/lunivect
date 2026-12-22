# 2026-12-23 · T5-OPUS-G 第 3 步：滚动条（Claude）

分支 `claude/T5-OPUS-G-bars`，从 `claude/T5-OPUS-G-scroll` 分出，设计见 `RFC-0037` §4。

## 做了什么

- `src/ui/ui_scrollbar.c`：所有可滚动控件共用的滚动条，包括绘制、拖动、翻页、按住连续翻、`Shift` + 点击跳转、淡入淡出。原来 `ListView`、`TreeView`、`TableView` 各有一份，删掉了。
- `ScrollView`、`TextArea`、`PropertyGrid` 以前没有滚动条，现在有。
- 新属性 `scrollBarStyle`（编号 150）：`auto`、`classic`、`overlay`。`PropertyGrid`、`TextArea` 增加 `scrollBarVisibility`。
- 控件接入时实现 `scroll_bars`：说明滚动条在哪里、能看见多少。滑块的位置由 `scroll_range` 得出，控件不用算。

## 与原设计不同的地方（RFC 已改）

- 多了 `auto`，作为默认值。这样以前有滚动条的控件样子不变，以前没有的也不会挤占内容。
- 在滚动条上按下不移动焦点。
- 两条滚动条之间的角落不属于任何一条，点它没有反应，也不会点到下面的内容。

## 顺带改的（#437 复审的意见）

- `ListView` 滚到末尾时，行比估计的矮，底部会留空白（估计 32、实际 28 时约 100 DIP）。测试 `ui.scroll.list_has_no_gap`。
- 补了两条测试：视口放得下的行超过 2048 时窗口能停下来（`ui.scroll.list_of_tiny_rows_rests`）；用鼠标再次打开长子菜单，从第一项开始（`ui.widgets.overlays.menu_scroll_long_menu_wheel_kb_hover_and_submenu`）。

## 状态

- 测试：`ui.scroll.bar_*`（最小滑块、右键、按住翻页、滚轮途中抓住滑块、控件被销毁等）、`ui.pro.every_scrollbar_drags`（六种控件 × 两种样式 × 两种书写方向）、`ui.pro.scrollbar_room`、`ui.pro.overlay_bar_always`、`ui.pro.table_scrollbar_at_the_bottom`、`ui.pro.text_area_bar_corner`；参考图 `ui_scrollbars_light`、`ui_scrollbars_dark_rtl`。
- 改坏过 22 处，都有测试能发现。
- 未在 macOS、Wayland 和触屏上测试。Metal 的参考图还没有，等 macOS 的运行结果。

## 没有做的

- `RFC-0037` §5 `contentInsets`、§6 网格。
- 滚动条不避开 `contentInsets`，和 §5 一起做。
