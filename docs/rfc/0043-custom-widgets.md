# RFC-0043 · 应用自己写控件

- **状态**：Draft（2026-12-26，Claude）
- **任务**：待登记
- **关联文档**：`docs/api/01-c-api-conventions.md`、`RFC-0011` §6（控件类）、`RFC-0015`（布局加载）、`RFC-0017` §2.4（虚拟子节点）、`RFC-0023` §12（取控件的状态）、`RFC-0025` §8（手指）、`RFC-0037`（滚动、滚动条）、`RFC-0040` §5.3（列表的拖放回调）、`KI-318`、`KI-329`
- **修改已有决定**：`RFC-0023` §12 里“派生类的状态代替父类的”改为“默认代替，写了标志就接在后面”（§5）；`specs/lnvlb-format.md` 里 `metadata_hash` 的含义（§9.5）

目标：应用能自己做出十六进制、反汇编、终端、时间轴、节点图这类控件，只写它们特有的部分，其余用库里现成的。

依据是一次盲测：一个没看过源码的 AI 只凭文档写了一个十六进制控件 `HexView`（1418 行）。做出来了，但约 500 行在重做库里已有的东西，`.lnvl` 用不了，还要写 5 个探针程序才弄清行为。下文叫它“盲测”。

文件和行号都以提交 `238ec3629` 为准。写“盲测实测”的是那次测的，我没有重跑；写“读代码得出”的没有运行。没有核实的汇总在 §16.3。

---

## 1. 结论

| 项目 | 怎么做 |
|---|---|
| 滚动 | 新的基类 `ScrollArea`。控件说内容多大、哪一块滚动，画的时候问现在在哪里。滚轮、平滑、滚动条、手指、读屏、拖到边缘自动滚动都由核心做，和内置控件同一套代码 |
| 从有状态的控件派生 | 默认拒绝并说清原因；写 `LNV_WIDGET_CLASS_EXTENDS_BASE` 就真的接着父类做。自己填满回调的老程序不受影响 |
| 控件要用的东西 | 文本引擎、字体集合、文字样式、像素比、时间、主题令牌、剪贴板，都有函数可问 |
| 默认样子 | 类描述带默认样式规则，主题写了就用主题的 |
| 读屏 | 一个函数通知变化，一个属性隐藏内部节点。编号仍是 32 位，写明几十亿行怎么编 |
| `.lnvl` | 一份“控件描述”：运行时从 `LnvUi` 取，离线用同一份的 JSON 文件。依赖方向不变 |
| 小项 | 做 8 件，不做 4 件（§10） |
| 文档 | 指南一章、一个 300 行以内的例子、没有窗口的测试宿主、生成的令牌表 |

一个控件用上这些以后，`HexView` 约少 320 行（§11.1）。没有用到的程序预计最多多 3 KB（§13）。

## 2. 现状

| 能力 | 已有 | 缺什么 |
|---|---|---|
| 滚动 | 一张内部函数表 `LnvUiClassHooks_`（`src/ui/ui_internal.h:237`），滚轮、平滑、滚动条、手指、拖放时的边缘滚动都只认它 | 只能给本类设（`lnv_uireg_set_hooks_`，`ui_registry.c:296`），公开的类描述里没有 |
| 派生 | 没填的回调用父类的（`ui_registry.c:524-540`） | 状态不接着父类的（`:755`），于是父类的回调把子类的状态当成自己的 |
| 文字、比例、主题 | 内置控件用内部函数 | 没有公开函数 |
| 默认样子 | 内置主题里给每个内置控件写了规则 | 应用的控件没有地方写 |
| 读屏变化 | 8 个内部通知函数（`ui_semantics.c:1607-1700`） | 没有公开函数 |
| `.lnvl` | 实例化时按名字在 `LnvUi` 里找类、属性、事件（`layout_runtime.c:3134`） | 加载时的检查只认内置表（`layout_doc.c:323`） |

### 2.1 盲测报告里要更正的

| 报告里的说法 | 实际 |
|---|---|
| 内置 `ListView`、`ScrollView` 不支持手指拖动；27～31 号事件留给手势、还没做 | 报告用的是旧版。`238ec3629`（PR #500）已经做了：手指滚动、滑行、回弹在 `ui_touch.c`、`ui_scroll.c`，事件是 27～29（`ui.h:89-91`），30、31 不用 |
| 语义变化只有状态位和 `semantic_focused_sub_id` 会发 | 不全。名字叫 `value`、`min`、`max`、`selectedIndex`、`text`、`title`、`accessibleName`、`accessibleDescription` 的属性变了也发（`ui_semantics.c:1770` 起）。自己起名字的属性不发，结论不变 |
| 定时器“没有编号，不能取消” | 比这更糟：一个节点只有一个定时器，第二次请求比第一次晚时**直接丢掉**（`ui_events.c:3402-3408`） |
| 说支持 `.lnvl` 要给加载器一份描述 | 对。但实例化已经按名字查，不用改；写死内置表的只有三处：`layout_doc.c:323`、`:858`、`layout_runtime.c:3256` |
| `ui.h` 说 `LNV_WIDGETS_PRO` 含 `ToolBar`、`StatusBar`，和控件目录矛盾 | `ui.h` 说得对，错的是生成的目录和 `SKILL.md`：`metagen.py:1301` 的分组表漏了它们。`ui.h:1392` 自己也漏了 `CommandPalette`、`MenuBar`，实际登记 13 个（`ui_layout.c:2020-2034`） |
| 引用的 `ui.h` 行号 | 来自旧版头文件，对不上现在的。例如 `:985` 现在是 `:1023` |

任务书里“不许让 Layout 依赖 UI”的前提也要改一下：`Lunivect::Layout` 本来就依赖 `Lunivect::UI`（`tools/checks/modules.json`，`src/layout/CMakeLists.txt:58`）。真正要守住的是：`syntax/`、`sema/`、`binary/` 和 `layoutc`、`lnvl-ls` 只依赖 Core，UI 不依赖 Layout。本文两条都守住，不加新的依赖。

### 2.2 顺带发现的问题

读代码得出，没有运行，应登记成 KI：

- `lnv_list_view_*` 认派生类，只看状态指针不为空（`widget_list_view.c:2761`），然后把它当 `ListView` 的状态用。派生类自己填满回调、只有几字节状态时，调用 `lnv_list_view_set_model` 会写坏内存。`VideoView` 相同（`widget_video_view.c:713`）。§5 一起修。
- 滚动的移动量在内部变成 `float`（`ui_scroll.c:185`、`:498`，`ui_scrollbar.c:233`）。内容高 1.2e12 DIP 时，把滑块拖到底会差约 5.7 万 DIP（按 `float` 舍入算出来的）。现有控件到不了这么高，`ScrollArea` 会，§4.6 修。
- `ScrollView` 的测量结果不含自己的 classic 滚动条（报告说对了，`ui_layout.c:1608-1637`）。单独修，不在本文。

## 3. 共同的规则

### 3.1 放在哪里

- 类描述、回调表的新字段加在 `ui.h` 原结构的**末尾**。
- 函数放在新头文件 `include/lunivect/ui_custom.h`，它包含 `ui.h`。写控件的人只看这一个头文件。
- 布局的部分放 `layout.h`。

所有新函数标 `@stability experimental`，盲测复验（§14.3）通过后再改 `stable`。

### 3.2 结构怎么长大

`lnv_ui_register_widget` 现在要求 `desc->size >= sizeof(LnvWidgetClassDesc)`（`ui_registry.c:641`），直接加字段会让老程序登记失败。改成不小于**现在的**大小，也就是 `offsetof(LnvWidgetClassDesc, flags)`，新字段用 `LNV_DESC_HAS` 判断。`LnvLayoutLoadDesc` 同样处理（`layout_doc.c:294`、`:397`、`:449`）。先例：`LnvUiDesc.fonts`（`ui_tree.c:458`）。

`LnvWidgetSelf`、`LnvPropertyDesc`、`LnvEventDesc`、`LnvStyleSetter`、`LnvStyleRule`、`LnvScrollEventArgs` 没有 `size`，而且应用自己会建 `LnvWidgetSelf`，所以一个字段都不能加。要给控件的新东西一律用函数。

### 3.3 线程和时机

除 §9 里标明的，全部只能在 UI 线程调用；别的线程调用返回 `LNV_ERR_WRONG_THREAD`，返回值不是 `LnvResult` 的返回 0 或 NULL。

“平时”指 `init`、`event`、`property_changed`、定时器、应用自己的代码。“否”：返回 `LNV_ERR_PRECONDITION`，什么也不做；没有返回值的记一条错误日志。

| 函数 | 平时 | `measure` | `arrange` | `draw` 和读屏回调 |
|---|---|---|---|---|
| `lnv_scroll_area_set_content` | 能 | 否 | 能 | 否 |
| `lnv_scroll_area_state` | 能 | 能 | 能 | 能 |
| `lnv_scroll_area_scroll_to`、`_reveal`、`_follow_pointer` | 能 | 否 | 否 | 否 |
| `lnv_ui_text_engine`、`lnv_ui_fonts`、`lnv_node_text_style`、`lnv_node_content_scale`、`lnv_ui_time_ns`、`lnv_node_theme_token`、`lnv_ui_widget_user` | 能 | 能 | 能 | 能 |
| `lnv_ui_set_clipboard_text`、`lnv_ui_get_clipboard_text` | 能 | 否 | 否 | 否 |
| `lnv_node_semantics_changed` | 能 | 否 | 能 | 否 |
| `lnv_node_invalidate_layout`、`lnv_widget_append_internal` | 能 | 否 | 否 | 否 |
| `lnv_widget_set_timer`、`lnv_widget_cancel_timer` | 能 | 能 | 能 | 能 |

## 4. 滚动

### 4.1 核心已经有什么

内置的 `ListView`、`TreeView`、`TableView`、`TextArea`、`ScrollView`、`PropertyGrid` 都只填一张表，说三件事：还能往两边走多远（`scroll_range`）、走这么多（`scroll_by`）、滚动条放哪里（`scroll_bars`）。其余是共用的：

- 滚轮和平滑、手指滑行、回弹：`ui_scroll.c`（“控件自己记位置，动作只知道还差多远”，`:4-7`）。
- 滚动条的样子、拖动、翻页、淡出：`ui_scrollbar.c`。
- 手指归谁、什么时候算滚动：`ui_touch.c:297-341`、`:515-561`。
- 拖放到边缘时滚动：`ui_drop.c:708-729`。

所以缺的只是一条公开的路：替应用的类填这张表。

### 4.2 选哪条路

| | 甲：`LnvScroller` 对象（盲测报告的建议） | 乙：类描述里一个开关 | 丙：基类 `ScrollArea`（**建议**） |
|---|---|---|---|
| 应用写什么 | 创建、排列、转发每个事件、画、销毁 | 开关，再说内容多大 | `base = "ScrollArea"`，再说内容多大 |
| 忘了一步会怎样 | 少转发一种事件，手指或滚动条就不灵，没有提示 | 不会忘 | 不会忘 |
| 手指 | 核心要先知道这个控件能滚，才会把按下压住不发。对象在控件里面，核心看不到，还得另加接口 | 自然就有 | 自然就有 |
| 拖放的边缘滚动、读屏的滚动、`scroll_into_view` | 各要再接一次 | 自然就有 | 自然就有 |
| `smoothScroll`、`scrollBarStyle`、`scrollBarVisibility`、`contentInsets` 属性，`onScroll` 事件 | 应用自己声明、自己传进去 | 核心要偷偷给这个类加属性 | 从基类继承，现成的机制 |
| 主题里的规则（内置主题打开平滑滚动） | 写不到 | 要另想办法 | 给 `ScrollArea` 写一条，派生类都有（`ui_theme.c:1255`） |
| `.lnvl` | 每个控件自己带 | 要另外说明 | 基类在内置表里，自动认识 |
| 不用的程序 | 不链接 | 登记函数引用那张表，每个有界面的程序都带上 | 只有调用 `lnv_ui_register_widget_scroll_area` 的才有，和其他内置控件一样 |
| 一个控件里放两个滚动区 | 能 | 不能 | 不能，拆成两个控件 |

丙胜在它用的都是已有的机制：继承、主题、按需登记。甲唯一的好处是一个控件里能有几个滚动区，这很少见，而且拆成两个节点更好（焦点和读屏也要分开）。

代价：派生自 `ScrollArea` 就不能再派生自 `Panel` 白得它的背景和边框。§7 的默认规则补上了这一点，三行就有同样的样子。

### 4.3 别家怎么做

| | 控件说什么 | 控件还要自己做什么 | 数的类型 |
|---|---|---|---|
| Qt [`QAbstractScrollArea`](https://doc.qt.io/qt-6/qabstractscrollarea.html) | 每次尺寸变化时设两个滚动条的范围和页长 | 按滚动条的值画；`scrollContentsBy` 里决定怎么重画；冻结的表头用 `setViewportMargins` 留边，另放一个控件 | [`int`](https://doc.qt.io/qt-6/qabstractslider.html) |
| WPF [`IScrollInfo`](https://learn.microsoft.com/en-us/dotnet/api/system.windows.controls.primitives.iscrollinfo) | 范围、视口、偏移各两个 | 24 个成员全部自己写：一行、一页、滚轮在四个方向上各一个方法 | `double` |
| GTK [`GtkScrollable`](https://docs.gtk.org/gtk4/iface.Scrollable.html) | 收到两个 `GtkAdjustment`，分配尺寸时用 [`gtk_adjustment_configure`](https://docs.gtk.org/gtk4/method.Adjustment.configure.html) 填好 | 监听值的变化，移动内容；要放进 `GtkScrolledWindow` 才有滚动条和手势；`get_border` 说出不滚动的边 | `double` |
| Flutter [`Scrollable`](https://api.flutter.dev/flutter/widgets/Scrollable-class.html) 和 [`ViewportOffset`](https://api.flutter.dev/flutter/rendering/ViewportOffset-class.html) | 排版时报告视口大小、最小和最大位置；`correctBy` 不打断滚动地修正 | 自己写视口或 [`RenderSliver`](https://api.flutter.dev/flutter/rendering/RenderSliver-class.html)（收到约束，回报几何）；两个方向要另一套 [`TwoDimensionalScrollable`](https://api.flutter.dev/flutter/widgets/TwoDimensionalScrollable-class.html) | `double` |

我们的选法：

- **像 Flutter 和 GTK**：控件在排列时报告内容大小，核心管位置和动作。位置用 `double`。
- **不像 GTK 和 WPF**：滚动条属于控件自己，不用外面再套一层。应用少一个节点，滚动区也可以只是控件的一部分。
- **不像 WPF**：控件不实现“往下一行”之类的方法。
- **不像 Qt**：没有整数范围，1 TB 的数据不用换算比例。
- 起点可以不是 0（Flutter 的 `minScrollExtent` 也是这样）。这一个字段解决了节点图的负坐标，也解决了终端丢掉最旧的行（§4.5），所以不需要 `correctBy`。

### 4.4 接口

`metadata/widgets/ScrollArea.json`：抽象类，基类 `Control`，内容模型 `none`，角色 `scroll_view`，属性 `smoothScroll`、`scrollBarStyle`、`scrollBarVisibility`、`contentInsets`，事件 `onScroll`。登记函数照例生成在 `ui_widgets.h`：`lnv_ui_register_widget_scroll_area`，放进 `LNV_WIDGETS_LAYOUT` 组。

`ui_custom.h`：

```c
/* ==== ScrollArea: the base of widgets that scroll (RFC-0043 §4) ============================== */

#define LNV_SCROLL_STICK_BOTTOM   0x1u /* while the end is in view it stays in view when the content or the view changes */
#define LNV_SCROLL_STICK_RIGHT    0x2u
#define LNV_SCROLL_WHEEL_SIDEWAYS 0x4u /* the wheel moves the content sideways, and with Shift up and down */

/**
 * What a widget based on ScrollArea has to scroll. All of it is in DIP. The content has coordinates of its own, which
 * begin at x, y: they may be negative, and may change while it is scrolled.
 * @stability experimental
 */
typedef struct LnvScrollContent {
    uint32_t size;
    uint32_t flags;                   /* LNV_SCROLL_* */
    LnvRect area;                     /* local to the node: the part of it that scrolls, with room for the bars. What is
                                       * beside it, such as headers and row numbers, stays where it is */
    double x, y;                      /* where the content begins; usually 0 */
    double width, height;             /* >= 0. Exact to a pixel up to 1e13 */
} LnvScrollContent;

/** @return `size` set, the rest 0. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvScrollContent lnv_scroll_content_default(void)
{
    LnvScrollContent c;
    memset(&c, 0, sizeof(c));
    c.size = (uint32_t)sizeof(LnvScrollContent);
    return c;
}

/**
 * Where the content of a ScrollArea is now.
 * @stability experimental
 */
typedef struct LnvScrollState {
    uint32_t size;
    uint32_t reserved;                /* 0 */
    LnvRect view;                     /* local to the node: where the content is seen. Clip to it, and draw what is at
                                       * (cx, cy) of the content at (view.x + (float)(cx - x), view.y + (float)(cy - y)) */
    double x, y;                      /* the content at the top left corner of `view`; on a whole pixel. Before the
                                       * beginning or beyond the end while a finger pulls it there, or below contentInsets */
    double pos_x, pos_y;              /* the scroll position, as in lnv_scroll_area_scroll_to */
    double min_x, min_y;
    double max_x, max_y;              /* the position goes from min to max; equal: nothing to scroll */
} LnvScrollState;

/** @return `size` set, the rest 0. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvScrollState lnv_scroll_state_init(void)
{
    LnvScrollState s;
    memset(&s, 0, sizeof(s));
    s.size = (uint32_t)sizeof(LnvScrollState);
    return s;
}

/**
 * Say what `node`, whose class is based on ScrollArea, has to scroll. Only for the class itself: call it in `arrange`,
 * each time, and in `event` when the content changes together with the position, as with zooming.
 * The position stays where it is in the content if that is still possible. This raises no onScroll and does not end a
 * motion that runs. Out of layout the widget is arranged and drawn again.
 * A classic scrollbar takes room from `area`, and only this function knows whether there is one: lay out what depends on
 * the width in `*out_view`, and if that changes the height, call this again. In the same `arrange` a bar that has appeared
 * stays, so the second answer is final.
 * @param out_view  receives LnvScrollState.view; may be NULL.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not based on ScrollArea; a number that is not finite, or a negative size),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (measure, draw, semantics), LNV_ERR_WRONG_THREAD. `*out_view` is zero
 *         then, and nothing has changed.
 * @ownership Copies `content`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_set_content(LnvUi *ui, LnvNode node, const LnvScrollContent *content, LnvRect *out_view);

/**
 * Where the content is now. Can be called everywhere, also in `draw`. Zero until lnv_scroll_area_set_content was called.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Writes to `*io_state`, as much as its `size` says.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_state(const LnvUi *ui, LnvNode node, LnvScrollState *io_state);

/**
 * Scroll to a position, limited to what there is. A NaN leaves that axis alone. Raises onScroll if something has moved.
 * Before the first layout the position is kept and taken with the first lnv_scroll_area_set_content.
 * @param animate  go there smoothly; at once with reduced motion.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if an onScroll handler has destroyed `node`),
 *         LNV_ERR_PRECONDITION (layout, draw, semantics), LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_scroll_to(LnvUi *ui, LnvNode node, double x, double y, bool animate);

/**
 * Scroll as little as needed to show a rectangle of the content, clear of contentInsets. If it is larger than the view,
 * its beginning is shown. `x` or `y` NaN: leave that axis alone.
 * @param align  LNV_LIST_SCROLL_NEAREST, or where to put it: _START, _CENTER, _END.
 * @return As lnv_scroll_area_scroll_to.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_reveal(LnvUi *ui, LnvNode node, double x, double y, double width, double height,
                                         LnvListScrollAlign align, bool animate);

/**
 * For selecting with the pointer: while it is outside of the view the content moves after it, the faster the further out.
 * Call this in `event` for each POINTER_MOVE of the selection, with the pointer captured. After each step the class gets
 * LNV_UI_EVENT_SCROLL, and can select up to the pointer again. Ends by itself when the pointer is back inside, released or
 * cancelled.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: not a pointer event), LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Copies what it needs of `event`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_follow_pointer(LnvUi *ui, LnvNode node, const LnvUiEvent *event);
```

`LnvWidgetCallbacks` 末尾加一个回调。时间轴和节点图需要它（§11.3、§11.4），道理和内部的 `touch_part` 一样：

```c
    /* Optional (RFC-0043 §4.5; checked via LNV_DESC_HAS): a finger comes down at `local_point`, in a widget that can be
     * scrolled or is inside of one. Return the directions in which a drag from there is for the widget itself, such as a
     * handle or an item that can be moved; the others scroll. It only reads. NULL = every drag scrolls. */
    uint32_t (*touch_drag)(const LnvWidgetSelf *self, LnvVec2 local_point);        /* LNV_TOUCH_DRAG_X | _Y */
```

```c
#define LNV_TOUCH_DRAG_X 0x1u
#define LNV_TOUCH_DRAG_Y 0x2u
```

### 4.5 规则

**滚轮**
1. 控件的 `event` 先收到。返回 `true` 就到此为止，所以 Ctrl+滚轮缩放由控件自己接。返回 `false` 才由核心滚动。
2. 只有横向能滚时，竖着的滚轮也横着走，和横向的 `ListView` 一样（`widget_list_view.c:2205-2208`）。
3. 已经到头时不处理，外面的滚动控件接着滚。

**键盘**：核心不处理。带光标的控件自己移动光标，再调 `reveal`。`ScrollView` 现在也不处理按键（`ui_layout.c` 里没有按键）。

**手指**：核心照 `RFC-0025` §8 做。控件要知道的只有：
1. 能滚动时，按下先压着不发，确定不是滚动才送 `POINTER_DOWN`。所以按下就捕获指针的写法（鼠标选择）对手指也对。
2. 长按时控件返回 `true`，这根手指后面的拖动就归控件（选择文字用）。
3. 哪里一按就能拖，用 `touch_drag` 说。

**事件**
1. `onScroll` 只在位置真的变了时发；`set_content` 引起的不发，和现有控件一致。
2. `onScroll` 会冒泡，子节点里的滚动控件也会发到这里来。控件的 `event` 要先看 `event->target` 是不是自己。
3. `LnvScrollEventArgs` 是 `float`，不能改（§3.2）。要准的位置用 `lnv_scroll_area_state`，头注释写明。
4. 没有 `scrollOffset` 属性：`float` 过了 839 万 DIP 就不到一个 DIP 的精度。需要绑定时再说。

**坐标起点**
1. 节点图：`x`、`y` 是最左上的节点，可以是负数。
2. 终端：行的坐标用“从开始到现在的第几行 × 行高”。丢掉最旧的 1000 行，就把 `y` 加上 1000 行。画面不动，正在进行的滚动也不断。
3. 上面的内容量出来比估计的高：把 `y` 往前移同样多，下面的一切都不用动。

**冻结的部分**：`area` 之外的由控件自己在 `draw` 里画，横向的表头用 `state.x` 对齐。子节点一律裁剪到 `view`；冻结区里要放子节点时，做成旁边的另一个控件。滚轮和手指在整个节点上都有效，包括冻结的部分。

**精度**：核心里位置、范围、移动量全用 `double`。1e12 DIP 时 `double` 的间隔是 1.2e-4 DIP，1e13 时是 0.002。控件要守一条：先用 `double` 减掉 `state.x`、`state.y`，再转成 `float` 去画。头注释里的公式就是这样写的。

**从右到左**：位置总是从内容的左边算。要一开始停在右端就用 `LNV_SCROLL_STICK_RIGHT`。

### 4.6 实现要点

1. 状态记录（起点、大小、位置、`area`、`view`、条的显示、没用上的目标、跟随指针）约 200 字节，就是 `ScrollArea` 这个类的状态，按 §5 放在派生类的状态前面。`LnvUiNode_` 不变大，不另外分配。
2. 一张 `LnvUiClassHooks_`：`clips_children`、`child_area`、`scroll_range`、`scroll_by`、`scroll_bars`。其余用现成的。
3. 内部移动量改成 `double[2]`：`scroll_by`、`lnv_uiscroll_add_`、`_to_`、`_hold_`、`lnv_uisb_move_`。不是公共接口。六个内置控件跟着改签名，位置本来就是 `float` 的（`ScrollView`、`PropertyGrid`）在自己里面转。
4. `scroll_by` 之后标 `ARRANGE | RENDER`，和 `ListView` 一样，这样子节点的位置跟着更新。只画图的控件多花一次很短的 `arrange`。
5. 读屏：查询控件自己的信息以后，如果类有 `scroll_range` 而控件没有填滚动百分比，核心填上，并加 `LNV_SEM_ACTION_SCROLL`；动作也由核心做。类有虚拟子节点时，滚动**停下来**以后发一次 `STRUCTURE_CHANGED`，不是每帧一次。
6. `lnv_node_scroll_into_view` 和输入法避让把 `ScrollArea` 也算作能滚动的祖先。现在只认 `ScrollView`（`ui_layout.c:2458`、`:2556`）。
7. 跟随指针复用拖放边缘滚动的写法（离边缘越远越快，每帧一步，走整数像素）。用核心自己的定时器，应用的 `event` 看不到它。
8. `touch_drag` 接到 `lnv_uitouch_part_`（`ui_touch.c:108`）：没有内部 `touch_part` 而有这个回调的类，方向由它给。

### 4.7 不做

- 停在整行上（snap）、翻页式滚动：需要时在 `LnvScrollContent` 末尾加字段。
- 滚到一个位置还会变的目标（`ListView` 对没量过的行有，`wants_goal`）：控件可以再调一次 `reveal`。
- 滚动条上画标记（查找结果、改动）：代码编辑器会想要，以后加一个 `scroll_bar_marks` 回调。

## 5. 从有状态的控件派生

### 5.1 现在为什么崩溃

登记时，没填的回调抄父类的（`ui_registry.c:524-540`），状态大小却只用子类的（`:755`）。父类的回调拿到子类的状态，按自己的结构去读。`ListView` 的派生类 `state_size` 为 0 时，建节点就访问空指针（KI-329）。从 `Menu` 派生也一样（KI-318）。填满全部回调的不崩溃（盲测实测）。

滚动、换位置、手指三样也都不继承：函数表只设在一个类上，换位置的表按编号查（`ui_reorder.c:15-23`）。

### 5.2 两种做法

| | (a) 接在父类后面 | (b) 登记时拒绝 |
|---|---|---|
| 应用得到什么 | 派生的 `ListView` 能滚动、换位置，只加自己的部分 | 清楚的错误，改用组合：把 `ListView` 放在自己的控件里面 |
| 崩溃 | 没有 | 没有 |
| 代码 | 约 1.2 KB。造 `LnvWidgetSelf` 的 29 处改成从一个函数取状态 | 约 0.3 KB |
| 每个内置控件 | 要把“编号等于我”改成“是我或接着我的”，并各有一个测试。`ScrollView` 6 处、`ListView` 1 处、`TreeView` 2 处、`TableView` 2 处、`TabView` 5 处；`TextField` 13 处、`TextArea` 17 处，散在 9 个文件里 | 不用动 |
| 以后的负担 | 内置控件的行为成了派生类的约定，改内部要多想一层 | 没有 |
| 已有程序 | 如果默认打开：填满回调的派生类会突然多出父类的状态和函数表，行为会变 | 填满的照旧能用 |

### 5.3 建议：默认 (b)，写标志才 (a)

`ScrollArea` 一定要 (a)，所以那套机制反正要写。区别只在对谁开放。

`LnvWidgetClassDesc` 末尾：

```c
    /* From here on read only if `size` covers it (RFC-0043). */
    uint32_t flags;                        /* LNV_WIDGET_CLASS_* */
    const LnvStyleRule *default_rules;     /* §7; copied */
    uint32_t default_rule_count;
    void *user;                            /* borrowed; lnv_ui_widget_user */
```

```c
/* The class goes on where its base class ends: both have their own state, and each callback gets the state of the class that
 * it was written for. Needed if the base has a state, unless the class fills in every callback that the base has. */
#define LNV_WIDGET_CLASS_EXTENDS_BASE 0x1u
```

登记时的规则：

| 父类（或更上面的）有状态 | 标志 | 父类有的回调全填了 | 结果 |
|---|---|---|---|
| 没有 | 不论 | 不论 | 和现在一样 |
| 有 | 写了 | 不论 | 接在后面。父类没有开放：`LNV_ERR_INVALID_ARGUMENT` |
| 有 | 没写 | 是 | 和现在一样：自己的状态、自己的回调，不继承函数表 |
| 有 | 没写 | 否 | `LNV_ERR_INVALID_ARGUMENT` |

错误文字：

```text
lnv_ui_register_widget: 'HexList' is based on 'ListView', which has a state of its own. Set LNV_WIDGET_CLASS_EXTENDS_BASE in
`flags`, or fill in the callbacks that would get the wrong state: draw, event, semantic_info
lnv_ui_register_widget: 'MyField' cannot extend 'TextField'. Put a TextField inside with lnv_widget_append_internal
```

**接在后面时的行为**

| 回调 | 怎么调 |
|---|---|
| `init` | 父类先，子类后。子类失败时，父类已经做的由它的 `fini` 收拾 |
| `fini` | 子类先，父类后 |
| `event` | 子类先；返回 `false` 才轮到父类 |
| `property_changed` | 父类先，子类后 |
| 其余 | 子类填了用子类的，没填用父类的 |

- 内部函数表、换位置的表、手指的表都从最近的有表的父类继承。
- `state_size`、`state_align` 仍然只写自己的。父类的在前面，内存还是一块。父类的状态在开头，所以内置代码里直接转换 `n->widget_state` 的地方照样对。
- `semantic_role`、`focusable`、`content` 仍然不继承（现在就这样，`ui_registry.c:749-753`），写进指南。
- `lnv_node_widget_state` 放宽：`expected_class` 是节点的类，或者它一路接下来的某个父类，返回那个类自己的一段。现在只认完全相同（`ui_tree.c:1702`）。返回内置类的状态仍然不行。
- 应用自己的类之间也能接。

**1.0 开放哪些内置类**：`ScrollArea`、`ScrollView`、`ListView`、`TreeView`、`TableView`、`TabView`。后面五个合计 16 处判断，KI-329 正好说的是它们，测试也已经有架子（`ui.scroll.derived_class`、`ui.reorder.derived_classes`）。`TextField`、`TextArea` 不开放：判断太散，而且想改它们的多半是要一个自己的编辑器，那要用 `Lunivect::Ext`。

**同时修**：`lnv_list_view_*`、`lnv_video_view_*` 等取状态时改用一个函数，它只在状态真的是这个类的时候给指针，否则返回 `LNV_ERR_INVALID_ARGUMENT`（§2.2）。

**会受影响的程序**：没填满回调、靠把 `state_size` 填得很大碰巧能跑的。它们以后在登记时得到错误，写进 `CHANGELOG.md`。仓库里的两个测试就是这样写的，改成写标志。

**要记在 `ui_registry.c` 注释里的一条**：以后给内置控件补一个它从前没有的回调时，填满了回调的老派生类会因此“没填满”。这种回调只对写了标志的类继承，不参与检查。
