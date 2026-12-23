# 2026-12-23 · T5-OPUS-G 第 4 步：contentInsets（Claude）

分支 `claude/T5-OPUS-G-insets`，从 `claude/T5-OPUS-G-bars` 分出，已并入包含 #438 的 `main`。设计见 `RFC-0037` §5。

## 做了什么

- 新属性 `contentInsets`（编号 151，`Thickness`，默认 0）：`ScrollView`、`ListView`、`TreeView`、`TableView`、`PropertyGrid`、`TextArea`。
- 第一行的位置 = 视口顶 + 上边距 + 行偏移 − 滚动位置；最大滚动位置 = 上边距 + 内容 + 下边距 − 视口高，不小于 0。所以滚动位置仍从 0 开始。没有内容时不能滚动。
- 边距后面也创建行、画出来、点得到，读屏软件也读得到。
- 键盘、`scroll_to_index`、`lnv_node_scroll_into_view` 把行停在边距之间；滚动条、翻页、滚轮一格的上限按边距之间的高度算。
- 公用的计算在 `src/ui/ui_scroll.c`：`lnv_uiscroll_insets_`、`lnv_uiscroll_inside_`、`lnv_uiscroll_max_`、`lnv_uiscroll_nearest_`、`lnv_uiscroll_wheel_view_`。
- `metadata/ids.json` 里 `smoothScroll` 写了两遍，删掉了一个。

## 各控件的细节

- `TableView`：表头始终在最上面，上边距在表头下面。行的背景占满整宽，选中标记和焦点框在左右边距里侧。
- `PropertyGrid`：下边距在说明区上面，说明区不动。
- 左右边距不随书写方向互换，和 `padding` 一样。
- 负数按 0 处理，非有限值在设置时拒绝。边距比视口大时，边距之间按 0 算，不出错。
- 改变边距不会保持当前行不动，只把滚动位置收回到范围内。

## 没有边距时也变了的行为

“滚到看得见”现在都用 `lnv_uiscroll_nearest_`（和 CSS 的 `nearest` 相同）。只影响比视口还高的行：

- 以前：反复请求时，在“顶对齐”和“底对齐”之间来回跳。
- 现在：视口里只有这一行时不动；否则对齐离得近的那一端，再次请求也不动。

改它是因为边距可以把可见部分压到 0，那时每一行都比视口高。测试 `ui.pro.insets_row_higher_than_the_view`，六种控件，有边距和没有边距都测。

## 状态

@STATUS@

## 没有做的

- `RFC-0037` §6 网格，在下一个分支 `claude/T5-OPUS-G-tiles`。
- 登记了两个原来就有的问题，没有修：`KI-341`（`lnv_node_scroll_into_view` 不滚动列表）、`KI-342`（`TextArea` 变高后，滚动位置到绘制时才收回）。
