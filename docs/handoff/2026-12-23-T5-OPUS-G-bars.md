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
- 改坏过 48 处，都有测试能发现。
- macOS 的 CI 跑过一次（审查修改之前）：只有缺参考图和两处测试自己的错误，已改。Metal 的参考图取自那次运行，与 D3D11 的相差不超过 1（满分 255）。
- 未在 Wayland 和触屏上测试。125% 和 150% 缩放由审查者离屏画过，没有放参考图。

## 审查之后改的

- `ScrollView` 有内边距时，悬浮的条盖住内容并抢走点击。现在在内边距里（`ui.scroll.bar_in_the_padding`）。
- 从 `ScrollView` 派生的类，内容变成 0×0；更早以前还会写坏派生类的状态（`ui.scroll.derived_class`、`KI-329`）。
- 和页面一样宽的列表，自己的条够不到（`ui.scroll.bar_inside_a_page`）。
- 拖动：内容变长时滑块离开指针；右键中断拖动；父节点收到点击；松开时指针不在条上，条不消失；禁用后拖动不结束（`ui.scroll.bar_drag_goes_on`、`ui.scroll.bar_always_and_disabled`）。
- 只有一个方向写 `always` 时，另一个方向也一直显示。
- 派生类收到读屏软件的查询和滚动请求时，按错误的类型读它的状态。现在不报告滚动位置，滚动请求返回 `LNV_ERR_UNSUPPORTED`（`ui.scroll.derived_class`）。
- 审查者的探针改成了测试：`ui.scroll.bar_into_view`、`ui.pro.table_track_right_to_left`、`ui.pro.property_grid_beside_its_bar`、`ui.pro.text_area_and_its_bars`。

## 没有做的

- `RFC-0037` §5 `contentInsets`、§6 网格。
- 滚动条不避开 `contentInsets`，和 §5 一起做。
