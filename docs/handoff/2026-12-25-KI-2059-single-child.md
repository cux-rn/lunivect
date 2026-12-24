# 交接：KI-2059 · 面板里的子节点按 `hAlign`、`vAlign` 摆放

- **日期**：2026-12-25
- **分支**：`claude/KI-2059-single-child`，叠在 `claude/KI-batch-widgets-2`（#476）上
- **状态**：in progress（代码、测试、文档写完，待审查和 CI；Metal 参考图还没有更新）
- **作者**：Claude

## 现在的样子

- `Panel`、`Window`、`Tooltip` 自己有固定大小、最小大小，或者被外面拉伸时，子节点的 `hAlign`、`vAlign` 都起作用。以前总是占满。
- `Button` 里放子节点时，默认居中，和按钮自己的文字一样。以前按钮有固定大小就靠左上，没有就居中。子节点写了 `hAlign`、`vAlign` 就听它的，写 `fill` 就占满。
- 宽度写死或有 `maxWidth` 的文字，高度按它真正得到的宽度算。
- 在按基线对齐的 `Row` 里，盒子里的文字和旁边的文字在同一条线上，`vAlign` 是哪种都一样。例外：子节点写 `height = fill` 又有 `maxHeight`，同时 `vAlign` 是 `center` 或 `end`，这时差最大高度与自然高度之差的一半（`center`）或全部（`end`），见 `KI-2092`。

## 需要知道的

- 测量在 `lnv_w_measure_single_child_`（`src/ui/widgets/widget_common.c`）；摆放在引擎里，按钮的“默认就是居中”由 `lnv_uilay_arrange_child_` 的参数 `stretch_is_center` 告诉它。不要在控件里先把格子缩小：子节点的百分比会再算一遍。子节点会不会占满某个方向由 `lnv_w_child_fills_` 判断：不会占满，就不把最小值传给它，让它说出自己要多大。
- **`hAlign`、`vAlign` 改变后现在会重新测量**（`metadata/widgets/Node.json` 的 `affects`），以前只重新摆放。拿它们做动画的界面会多一次测量，两个属性都不能插值，所以不会每帧发生。
- `SplitView` 的格子、`Row`/`Column` 里按比例分的子节点仍然总是占满。
- 自定义控件自己调用 `lnv_widget_measure_child` 时，规矩相同：把自己的最小值传下去，子节点就会占满。

## 测试

| | 结果 |
|---|---|
| 新用例 `ui.layout.one_child_alignment`（三种控件 × 固定或最小大小 × 两个方向 × 16 种对齐）、`one_child_sizes` | 旧代码上都失败；`one_child_baseline` 在旧代码上通过，防止基线以后走样 |
| Windows，MSVC Debug | `ui.*` 各组和 `layout.*` 82 个，0 失败；完整构建通过 |
| Linux，Clang ASan+UBSan+LSan | `ui.layout`、`ui.widgets`、`ui.pro`、`ui.drag`、`ui.style`、`ui.scroll`、`ui.events`、`ui.viewports`，0 失败 |
| Golden | 四个后端各 42 张界面图，只有 `ui_combo_toast_*` 三张变了（下拉列表的文字在行里居中），已更新；四个后端之间最多差 3/255。画廊的 `gallery_selection_hc_100` 也变了：顶上按钮里的文字下移 2 像素，到了正中间；D3D11、Vulkan 已更新，播放器和节奏示例没有变化 |
| 独立审查 | 48000 个穷举布局和 5000 棵随机树，新旧对照；发现百分比算两遍，已改，用例 `one_child_percent` |
| 故意改坏 | 16 处，发现 15 处。没发现的一处只在外边距比整个框还大时才有区别 |

没有测：macOS（三张 `ui_combo_toast_*` 和 `gallery_selection_hc_100` 的 Metal 参考图要从 macOS 的 CI 取）、Android、iOS。
