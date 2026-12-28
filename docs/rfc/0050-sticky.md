# RFC-0050：吸顶

- 状态：Accepted（Claude，2026-12-28）
- 任务：`T6-FX-10`（吸顶部分）
- 模块：`Lunivect::UI`
- 取代：`RFC-0029` §6.3 里“吸顶定位”那一条的草稿

## 1. 做什么

滚动时，一组内容的标题停在上边，直到这一组滚完，被下一组的标题顶走。

| 例子 | 用什么写 |
|---|---|
| 设置页、文章：分组标题、工具条滚到顶上就停住 | `ScrollView` 里的任何控件写 `sticky = "top"` |
| 详情页底下的操作条，滚到它自己的位置之前一直贴在底边 | `sticky = "bottom"` |
| 联系人按字母分组、曲库按专辑分组、几十万行 | `ListView`：委托里加 `header_of` |

不做：横向的（`left`、`right`）；几层标题叠在一起停住（两层各写 `stickyOffset` 可以做到）；`TreeView` 停住上级（VS Code 那种）；吸住时换样式（要的话以后加 `:stuck`）。`TableView` 的表头本来就不滚。

## 2. `ScrollView`

| 属性 | 编号 | 类型，默认 | 写在 |
|---|---|---|---|
| `sticky` | 220 | `Enum`，`none`；`top`、`bottom` | 所有控件 |
| `stickyOffset` | 221 | `Float`，0（DIP，0–10000） | 所有控件 |

规则，说的是 `top`，`bottom` 上下反过来：

1. 只看**离它最近的那个滚动控件**，而且那要是一个能竖着滚的 `ScrollView`。是别的滚动控件（`ListView`、`ScrollArea`、`ZoomArea`、只能横着滚的 `ScrollView`……），或者不在滚动控件里：这时 `sticky` 没有效果。
2. 它照常占原来的位置，别的控件不受影响。要停的时候只是整个往下移，移动量是

   `移动 = clamp(线 - 原来的上边, 0, 父节点内容区的下边 - 原来的下边)`

   “线”是滚动控件可见范围的上边加 `contentInsets.top` 加 `stickyOffset`。都在同一个坐标里算。父节点放不下（右边是负数）时不移。移动量取到整像素，停住的字不会糊。所以每一组写成 `Column { 标题; 内容... }`，标题走到这一组的底就跟着走了；直接写在最外面的 `Column` 里就一直停着。
3. 移动进的是 `layout.bounds`：画、点击、弹出层的位置、读屏给出的框、`lnv_node_bounds` 都是移过的。`lnv_ui_measure` 之类只看大小的不变。拖动、滚动条的长度按原来的位置算。
4. 移动量不是 0 时，它画在兄弟的上面，点击也先问它；几个都移了的，按原来的次序。`zIndex` 不同的先按 `zIndex`。
5. 滚动只重新算这些控件的位置，不重新测量，也不重新排它们里面的东西。
6. 祖先有 `transform` 时，在滚动控件里面的那些按没有变换算（和现在的滚动一样）。
7. 用键盘移动焦点时，把焦点所在的控件滚到看得见的地方，要躲开停在上边和下边的控件：滚到那里以后停在那里的控件，横向上和它重叠的，盖住的范围不算可见范围。焦点就在停住的控件里面、而且看得见时不滚；那个标题已经跟着它那一组走了，就滚回看得见它的地方。`lnv_ui_move_focus` 以前不滚动，从这一版起会滚到看得见焦点的地方。
8. `lnv_ui_enable_motion` 的 `moveMotion`：吸住引起的移动不滑，停着的控件上面的内容变高、变矮时它也不滑。带着停住的标题退场的一组，标题留在看见它的地方。
9. `sticky`、`stickyOffset` 可以绑定，可以在布局文件里写，不能做动画。
10. 软键盘出来，这个滚动区要给它让位时，下边算到键盘的上边：停在下边的输入栏在键盘上面，不在它后面。

## 3. `ListView`

```c
typedef struct LnvListViewDelegate {
    ...
    /* The header of the group that row `index` is in, or LNV_LIST_NO_INDEX; of a header, itself. Rows above `index` only. */
    uint32_t (*header_of)(const LnvListModel *model, uint32_t index, void *user);   /* optional; at the end */
} LnvListViewDelegate;
```

标题就是模型里的一行，`create_item`、`bind_item` 照旧，用 `view_type` 区分。给了 `header_of`：

1. 最上面看得见的那一行属于哪一组，那一组的标题就停在上边（`contentInsets.top` 处）。下一组的标题上来时把它顶走，两个标题不重叠。
2. 停住的标题**总是有节点**，不管它自己滚出去多远。它就是那一行的节点，不是复制品：状态、选中、焦点都在。
3. 画在别的行上面，点击先问它。
4. `header_of` 每次更新最多问 `看得见的行数 + 2` 次，不扫描整个模型。返回比 `index` 大的数、不小于行数的数，按 `LNV_LIST_NO_INDEX` 算，记一次日志。
5. `lnv_list_view_scroll_to` 用 `START`、`NEAREST`，键盘上下键，拖放时自动滚动：目标行停在标题下面，不会被盖住。目标自己就是标题时，它到最上面。
6. 模型增删、行高改变以后重新算。`RFC-0047` 的行动画：停住的标题不滑，别的行照旧。
7. 拖放：停住的标题上面不是落点。
8. 读屏的次序还是模型的次序。
9. `minTileExtent`（网格）和横着的列表不问 `header_of`。

头文件里 `LnvListViewDelegate` 变大，按 `size` 判断有没有这一项；`lnv_list_view_delegate_default` 把它设成 `NULL`。

## 4. 代价

- 没有写 `sticky` 的界面：滚动时只多一次“有没有这样的控件”的判断，不多分配。
- 有 `n` 个：每次滚动 O(n × 它在滚动控件里的深度)。界面只记住写了 `sticky` 的控件，不去找。
- 体积（Windows x64，Release）：所有用界面的程序多 4.6 KB，其中 1.5 KB 是让焦点躲开停住的控件；用 `ListView` 的再多 3 KB。比原来估的（各 1.5 KB）大：`sticky` 是所有控件的属性，布局文件里也能写，做不到不用就不链接。

## 5. 测试

- 位置：手写一遍规则 2 当作对照，随机的树（1–4 层，内边距、`stickyOffset`、比父节点高的标题、`contentInsets`、有没有滚动条、RTL、缩放 1 到 2）、随机滚动，逐个比较移动量；同一棵树不写 `sticky` 时别的控件的位置一样。
- 画和点击：停住的标题盖住内容；点它点到的是它；它移走以后点到的是内容。
- 弹性滚动到头、改窗口大小、换父节点、隐藏、销毁、改 `sticky`、换属性绑定以后都对；ASan。
- 键盘焦点躲开停住的控件。
- `ListView`：一百万行、每组随机 1–500 行，随机滚动和增删：停住的是该停的那一行，和下一个标题不重叠，`header_of` 的次数；`bind_item` 不多绑；选中、焦点在停住的标题上；坏的返回值。
- 参考图一张：两组，正在被顶走。
