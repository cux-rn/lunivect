# RFC-0043 · 应用自己写控件

- **状态**：Accepted（2026-12-26，Claude；§16.2 的七条都按建议定下）
- **任务**：`T5-UI-11`（PR 1、2）、`T5-UI-12`（`.lnvl`）、`T5-UI-13`（指南、例子、复验）、`T5-UI-14`（盲测以后补的，§17）、`T5-UI-15`（第三次盲测以后补的，§18）
- **关联文档**：`docs/api/01-c-api-conventions.md`、`RFC-0011` §6（控件类）、`RFC-0015`（布局加载）、`RFC-0017` §2.4（虚拟子节点）、`RFC-0023` §12（取控件的状态）、`RFC-0025` §8（手指）、`RFC-0037`（滚动、滚动条）、`RFC-0040` §5.3（列表的拖放回调）、`KI-318`、`KI-329`
- **修改已有决定**：`RFC-0023` §12 里“派生类的状态代替父类的”改为“默认代替，写了标志就接在后面”（§5）；`specs/lnvlb-format.md` 里 `metadata_hash` 的含义（§9.5）

目标：应用能自己做出十六进制、反汇编、终端、时间轴、节点图这类控件，只写它们特有的部分，其余用库里现成的。

**PR 1 实现时定**（2026-12-26；正文已照此改）：

- 写了 `LNV_WIDGET_CLASS_EXTENDS_BASE` 就一律接在父类后面，不看父类有没有状态（§5.3）。
- 再开放 `Button`、`Slider`、`Text`。`TextField`、`TextArea` 仍不开放（§5.3）。
- 没有任何代码的子类（`callbacks` 是 NULL 或全空，`state_size` 是 0）不写标志也接在后面，父类要是开放的（§5.3）。
- 父类是 `ScrollArea` 或接着它的类时，不写标志也一律接在后面（§5.3）。
- `touch_drag` 对每个自定义类都有效，不只是没有内部 `touch_part` 的（§4.6 第 9 条）。
- `lnv_uiscroll_add_` 和 `_hold_` 仍收 `float`：滚轮和手指一次走的量很小，只有位置和目标要 `double`（§4.6 第 3 条）。
- 滚轮横着走（`LNV_SCROLL_WHEEL_SIDEWAYS`）只管鼠标滚轮；触控板的两个方向照原样（§4.5）。
- 停在末尾和正往末尾去的，内容变长时离末尾的距离不变，否则动作永远追不上不断变长的内容（§4.5）。

**PR 2 实现时定**（2026-12-26；正文已照此改）：

- 编辑菜单：菜单项能不能点仍然由作用域里的命令决定，命令不可用就是灰的；找不到命令、而有焦点的是自己写了 `event` 的控件时才变成可点（§10.3）。
- 默认规则里的令牌在主题里有、类型却不对的，当作没有这个令牌（§7.2）。
- 默认规则写了这个类没有、又不能继承的属性，登记失败（§7.2）。
- 隐藏的节点不发任何变化，虚拟子节点跟着它一起隐藏；从隐藏变成显示时先发一次结构变化，隐藏期间变过的不补发（§8.2）。
- 同一帧里几次 `lnv_node_semantic_states_changed`，变过的位合起来，不会互相抵掉（§8.1）。
- 父类是 `ListView`、`ScrollView`、`TabView`、`TableView`、`TreeView` 的类不能有内部子节点（§10.1）。

**PR 3 实现时定**（2026-12-26 审定；正文已照此改）：

- 只有 `NodeRef` 的属性算“只能在 C 里设”：它留在表里并带标志，也导出到 JSON，在布局里用就报 `LNVL3002`（§9.5 第 7 条）。
- 布局里写不出来的名字不进表，每个在日志里说一行。基类被并掉时，它的属性和事件归派生类（§9.5 第 8 条）。
- `--widgets` 的文件：多出来的键是错误，`metadata/widgets/*.json` 有的键都收；`format` 大于 1 单独报；一个文件可以只有一个控件（§9.4）。
- `lnvl-ls` 碰到坏的 `--widgets` 文件，说一次，然后接着用别的（§9.4）。
- 应用声明的可继承属性可以写在任何控件上，和 C 里一样；内置控件的不变（§9.5 第 12 条，审查后加）。
- 编译好的主题和样式表忘了带 `schema` 时，应用的 `Enum`、`Flags` 可能得到另一个值，日志里每个文档说一次；节点上的 `style` 问 `LnvUi`，没有这个问题（§9.5 第 5 条，审查后加）。

**PR 4 实现时定**（2026-12-27；正文已照此改）：

- 例子的上限从 300 行放宽到 420 行，读屏、拖出边缘接着选、全部移动键都留着（§12.2）。
- 指南另给一个 60 行以内、能编译能看见的最小控件，写在指南里，不另建目录（§12.1）。
- 例子和文档由 `tools/sdk/package_sdk.py` 放进 SDK，不由 `cmake --install`：文档本来就在那里收集。指南引用了而没有的例子让打包失败（§12.4）。

依据是一次盲测：一个没看过源码的 AI 只凭文档写了一个十六进制控件 `HexView`（1418 行）。做出来了，但约 500 行在重做库里已有的东西，`.lnvl` 用不了，还要写 5 个探针程序才弄清行为。下文叫它“盲测”；报告不在仓库里，用到的内容都写在本文里。

文件和行号都以提交 `238ec3629` 为准。写“盲测实测”的是那次测的，我没有重跑；写“读代码得出”的没有运行。没有核实的汇总在 §16.3。接口声明和 §11 的代码用 clang 21 按 C17 查过语法，声明另按 C++17 查过；没有实现，也没有运行。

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
| 文档 | 指南一章、一个 420 行以内的例子、没有窗口的测试宿主、生成的令牌表 |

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

起草时的前提“不许让 Layout 依赖 UI”也要改一下：`Lunivect::Layout` 本来就依赖 `Lunivect::UI`（`tools/checks/modules.json`，`src/layout/CMakeLists.txt:58`）。真正要守住的是：`syntax/`、`sema/`、`binary/` 和 `layoutc`、`lnvl-ls` 只依赖 Core，UI 不依赖 Layout。本文两条都守住，不加新的依赖。

### 2.2 顺带发现的问题

读代码得出，没有运行。第一条登记为 KI-2139，§10.3 的编辑菜单登记为 KI-2150：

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

`check_abi.py` 的规则都满足：不改已有的函数和常量，稳定的函数不引用试验的类型，稳定结构里的试验成员在注释里标明（`LnvLayoutLoadDesc.schema`）。它不比较结构的大小，所以老大小另有测试（§14.1“老程序”）。新字段的起点等于旧结构的大小，这一点在 x64 上用编译器核对过。

`LnvWidgetSelf`、`LnvPropertyDesc`、`LnvEventDesc`、`LnvStyleSetter`、`LnvStyleRule`、`LnvScrollEventArgs` 没有 `size`，而且应用自己会建 `LnvWidgetSelf`，所以一个字段都不能加。要给控件的新东西一律用函数。

### 3.3 线程和时机

除 §9 里标明的，全部只能在 UI 线程调用；别的线程调用返回 `LNV_ERR_WRONG_THREAD`，返回值不是 `LnvResult` 的返回 0 或 NULL。

“平时”指 `init`、`event`、`property_changed`、定时器、应用自己的代码。“否”：返回 `LNV_ERR_PRECONDITION`，什么也不做；没有返回值的记一条错误日志。

| 函数 | 平时 | `measure` | `arrange` | `draw` 和读屏回调 |
|---|---|---|---|---|
| `lnv_scroll_area_set_content` | 能 | 否 | 能 | 否 |
| `lnv_scroll_area_state` | 能 | 能 | 能 | 能 |
| `lnv_scroll_area_scroll_to`、`_reveal`、`_reveal_row`（§17.1）、`_follow_pointer` | 能 | 否 | 否 | 否 |
| `lnv_ui_text_engine`、`lnv_ui_fonts`、`lnv_node_text_style`、`lnv_node_content_scale`、`lnv_ui_time_ns`、`lnv_node_theme_token`、`lnv_ui_widget_user` | 能 | 能 | 能 | 能 |
| `lnv_ui_set_clipboard_text`、`lnv_ui_get_clipboard_text` | 能 | 否 | 否 | 否 |
| `lnv_node_semantics_changed`、`lnv_node_semantic_states_changed` | 能 | 否 | 能 | 否 |
| `lnv_node_invalidate_layout`、`lnv_widget_append_internal` | 能 | 否 | 否 | 否 |
| `lnv_widget_set_timer`、`lnv_widget_cancel_timer`、`lnv_layout_schema_create` | 能 | 能 | 能 | 能 |

## 4. 滚动

### 4.1 核心已经有什么

七个内置控件（`ScrollView`、`ListView`、`TreeView`、`TableView`、`PropertyGrid`、`TextArea`、`Menu`）都只填一张表，说三件事：还能往两边走多远（`scroll_range`）、走这么多（`scroll_by`）、滚动条放哪里（`scroll_bars`）。其余是共用的：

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

`metadata/widgets/ScrollArea.json`：抽象类，基类 `Control`，内容模型 `none`，角色 `scroll_view`，属性 `smoothScroll`、`scrollBarStyle`、`scrollBarVisibility`、`contentInsets`，事件 `onScroll`。登记函数照例生成在 `ui_widgets.h`：`lnv_ui_register_widget_scroll_area`。它**不进任何一组**，和 `Calendar`、`ColorPicker` 一样：`lnv_ui_register_builtin_widgets` 一个函数引用了所有组的控件，放进去的话几乎每个程序都会带上它。自定义控件的登记函数里先调一次，重复调用返回 `LNV_ERR_ALREADY_EXISTS`。忘了的话，错误文字直接说出该调哪个函数。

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
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not based on ScrollArea; a number that is not finite, a negative size, unknown flags),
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
 * Scroll to a position, limited to what there is: INFINITY is the end. A NaN leaves that axis alone. Raises onScroll if something
 * has moved. Before the first layout the position is kept and taken with the first lnv_scroll_area_set_content.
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
 * its beginning is shown. `x` or `y` NaN: leave that axis alone. What is beyond the end that the last
 * lnv_scroll_area_set_content gave cannot be shown: when the content has grown, call that first.
 * @param align  LNV_LIST_SCROLL_NEAREST, or where to put it: _START, _CENTER, _END.
 * @return As lnv_scroll_area_scroll_to.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_scroll_area_reveal(LnvUi *ui, LnvNode node, double x, double y, double width, double height,
                                         LnvListScrollAlign align, bool animate);

/**
 * For selecting with the pointer: while it is outside of the view, or over contentInsets, the content moves after it, the faster
 * the further out.
 * Call this in `event` for each POINTER_MOVE of the selection, with the pointer captured. After each step the class gets
 * LNV_UI_EVENT_SCROLL, and can select up to the pointer again. Ends by itself when the pointer is back inside, released or
 * cancelled.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: `event` is not of the pointer, or its `current` is not `node`),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION (also: `node` has not captured the pointer), LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_OUT_OF_MEMORY.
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
4. `LNV_SCROLL_WHEEL_SIDEWAYS` 只把鼠标滚轮转成横向，按 Shift 时上下走。触控板（`LNV_WHEEL_PRECISE`）两个方向照手指走。
5. 里面有 `ScrollView` 子节点时它先滚。它没有 `event`，由 `ScrollArea` 替它问。

**键盘**：核心不处理。带光标的控件自己移动光标，再调 `reveal`。`ScrollView` 现在也不处理按键（`ui_layout.c` 里没有按键）。

**手指**：核心照 `RFC-0025` §8.2 做，给鼠标写的选择代码对手指也对，不用另写：
1. 按下先压着不发。移动了就是滚动，控件什么也收不到。
2. 停住 500 ms，才发 `POINTER_DOWN`，接着发 `LONG_PRESS`。控件在 `POINTER_DOWN` 里捕获指针，后面的拖动就归它，于是长按之后拖动是选择。
3. 轻点时 `POINTER_DOWN`、`POINTER_UP`、`CLICK` 一起来。
4. 哪里一按就能拖、不用等，用 `touch_drag` 说。

现在自定义类有 `event`、而内容又不够滚动时，按下是马上发的（`ui_touch.c:325-327`，给画布用）。从 `ScrollArea` 派生的类改成和 `TextArea` 一样总是先等，否则同一个控件的手感会随内容多少改变。

**事件**
1. `onScroll` 只在位置真的变了时发；`set_content` 引起的不发，和现有控件一致。
2. `onScroll` 会冒泡，子节点里的滚动控件也会发到这里来。控件的 `event` 要先看 `event->target` 是不是自己。
3. `LnvScrollEventArgs` 是 `float`，不能改（§3.2）。要准的位置用 `lnv_scroll_area_state`，头注释写明。
4. 没有 `scrollOffset` 属性：`float` 过了 839 万 DIP，相邻两个数就差 1 DIP。需要绑定时再说。

**坐标起点**
1. 节点图：`x`、`y` 是最左上的节点，可以是负数。
2. 终端：行的坐标用“从开始到现在的第几行 × 行高”。丢掉最旧的 1000 行，就把 `y` 加上 1000 行。画面不动，正在进行的滚动也不断。
3. 上面的内容量出来比估计的高：把 `y` 减掉同样多，下面的一切都不用动。

**粘在末尾**（`LNV_SCROLL_STICK_*`）：内容或视口变化之前停在末尾的，或者有一个动作正往末尾去的，变化之后离末尾的距离不变。动作的目标跟着末尾走的话，每帧都有新输出时永远差一截（弹簧追不上匀速后退的目标）。

**冻结的部分**：`area` 之外的由控件自己在 `draw` 里画，横向的表头用 `state.x` 对齐。子节点一律裁剪到 `view`；冻结区里要放子节点时，做成旁边的另一个控件。滚轮和手指在整个节点上都有效，包括冻结的部分。

**精度**：核心里位置、范围、移动量全用 `double`。1e12 DIP 时 `double` 的间隔是 1.2e-4 DIP，1e13 时是 0.002。控件要守一条：先用 `double` 减掉 `state.x`、`state.y`，再转成 `float` 去画。头注释里的公式就是这样写的。

**从右到左**：位置总是从内容的左边算。要一开始停在右端就用 `LNV_SCROLL_STICK_RIGHT`。

### 4.6 实现要点

1. 状态记录（起点、大小、位置、`area`、`view`、条的显示、没用上的目标、跟随指针）248 字节（x64），就是 `ScrollArea` 这个类的状态，按 §5 放在派生类的状态前面。`LnvUiNode_` 不变大，不另外分配。
2. 一张 `LnvUiClassHooks_`：`clips_children`、`child_area`、`scroll_range`、`scroll_by`、`scroll_bars`。其余用现成的。
3. 内部移动量改成 `double[2]`：`scroll_by`、`lnv_uisb_move_`。不是公共接口。七个内置控件跟着改签名，在自己里面照旧转成 `float`。`lnv_uiscroll_add_`、`_hold_` 仍收 `float`：滚轮和手指一次走的量很小。动画滚到远处时目标是 `double`，由控件在 `scroll_range` 里给（`has_goal`）。
4. `scroll_by` 之后标 `ARRANGE | RENDER`，和 `ListView` 一样，这样子节点的位置跟着更新。只画图的控件多花一次很短的 `arrange`。
5. 读屏：查询控件自己的信息以后，如果类是 `ScrollArea` 或接着它，而控件没有填滚动百分比，核心填上，并加 `LNV_SEM_ACTION_SCROLL`；动作也由核心做。类有虚拟子节点时，滚动**停下来**以后发一次 `STRUCTURE_CHANGED`，不是每帧一次。
6. `lnv_node_scroll_into_view` 和输入法避让把 `ScrollArea` 也算作能滚动的祖先。现在只认 `ScrollView`（`ui_layout.c:2458`、`:2556`）。
7. 跟随指针复用拖放边缘滚动的写法（离边缘越远越快，每帧一步，走整数像素）。它是 `ui_scroll.c` 里的一个动作，不用定时器，应用的 `event` 只看到 `SCROLL`。每秒走 60 DIP，每远 1 DIP 再加 24，最多 2400；减少动态效果时也走。
8. 按下先等：`ui_touch.c:321` 现在按编号认 `TextArea`，改成也认从 `ScrollArea` 派生的类。
9. `touch_drag` 接到 `lnv_uitouch_part_`（`ui_touch.c:108`）：有这个回调的类先问它，返回 0 时再看内部的 `touch_part`。接着 `Slider`、`TableView` 的类也能用。
10. `LnvUiClassHooks_` 末尾加一个指针 `area`，指向只有 `ScrollArea` 有的四个函数：停下来了、滚到子节点、读屏的百分比、读屏的滚动动作。别的控件每张表只多 8 字节。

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
| 不论 | 写了 | 不论 | 接在后面。父类有状态而没有开放：`LNV_ERR_INVALID_ARGUMENT` |
| 有，是 `ScrollArea` 或接着它的类 | 没写 | 不论 | 接在后面 |
| 没有 | 没写 | 不论 | 和现在一样 |
| 有 | 没写 | 是 | 和现在一样：自己的状态、自己的回调，不继承函数表 |
| 有 | 没写 | 子类没有任何代码 | 接在后面。父类没有开放：`LNV_ERR_INVALID_ARGUMENT` |
| 有 | 没写 | 否 | `LNV_ERR_INVALID_ARGUMENT` |

- **写了标志就接**，不看父类有没有状态：写的人要的就是这个意思，结果不该随父类的内部变化。
- **`ScrollArea` 不用写标志**：离开了接续它没有用，没有第二种意思，也没有老程序。让人写一个只有一种正确值的标志，只会多一次失败。写了也照样接受。
- **没有任何代码的子类不用写标志**：`callbacks` 是 NULL 或全空，`state_size` 是 0。只改默认值、加属性是最自然的写法，这里也没有第二种意思。

错误文字：

```text
lnv_ui_register_widget: 'HexList' is based on 'ListView', which has a state of its own. Set LNV_WIDGET_CLASS_EXTENDS_BASE in
`flags`, or fill in the callbacks that would get the wrong state: draw, event, semantic_info
lnv_ui_register_widget: 'MyField': cannot extend 'TextField'. Of the built-in classes with a state only AnimatedImage, Button,
EffectText, GlassView, ListView, MirrorView, ParticleView, ScrollArea, ScrollView, Slider, TabView, TableView, Text, TiltView, TreeView and Viewport3D can be extended. Put a TextField inside of the widget instead
```

能选的类列在错误文字里，写错的人一看就知道。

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

**1.0 开放哪些内置类**：`ScrollArea`、`ScrollView`、`ListView`、`TreeView`、`TableView`、`TabView`，以及 `Button`、`Slider`、`Text`。没有状态的内置类写了标志都能接。中间五个合计 16 处判断，KI-329 正好说的是它们，测试也已经有架子（`ui.scroll.derived_class`、`ui.reorder.derived_classes`）。后三个有状态但很简单，“自己的按钮”是最常见的派生。`TextField`、`TextArea` 不开放：判断太散，而且想改它们的多半是要一个自己的编辑器，那要用 `Lunivect::Ext`。

**同时修**：`lnv_list_view_*`、`lnv_video_view_*` 等取状态时改用一个函数，它只在状态真的是这个类的时候给指针，否则返回 `LNV_ERR_INVALID_ARGUMENT`（§2.2）。`lnv_menu_open`、`lnv_dialog_open` 是例外：填满回调的老派生类照旧能打开，只是不再碰它的状态，拒绝会让原来能用的程序不能用。

**会受影响的程序**：没填满回调、碰巧能跑的（`state_size` 填得很大，或者父类是 `ScrollView`）。它们以后在登记时得到错误，写进 `CHANGELOG.md`。仓库里的两个测试就是这样写的，改成写标志。

**要记在 `ui_registry.c` 注释里的一条**：以后给内置控件补一个它从前没有的回调时，填满了回调的老派生类会因此“没填满”。这种回调只对写了标志的类继承，不参与检查。

## 6. 控件要用的东西

### 6.1 现状

内置控件用的内部函数都在：`ui->text`、`ui->fonts`，按节点生效的字体填样式的 `lnv_w_text_style_`（`widget_common.c:322`），像素比 `lnv_ui_effective_content_scale_`（`ui_internal.h:1212`），`ui->frame.time_ns`，节点生效的主题 `lnv_ui_effective_theme_`（`ui_theme.c:2248`），剪贴板 `ui->host`（`widget_text_edit_common.c:347-364`）。每个公开函数都只是薄薄一层。

参数一律是 `(ui, node)`，不用 `LnvWidgetSelf`：控件自己的公开函数（`hex_view_set_source(ui, node, …)`）不在回调里，手上没有 `self`。

### 6.2 接口（`ui_custom.h`）

```c
/**
 * The text engine that `ui` was created with, for layouts and for lnv_canvas_draw_glyph_run.
 * @return Borrowed pointer, or NULL if the UI has none (measure text as empty then), or on a wrong thread.
 * @ownership Owned by the application, which keeps it alive longer than `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvTextEngine *lnv_ui_text_engine(const LnvUi *ui);

/**
 * The fonts that the widgets of `ui` use, for LnvTextLayoutDesc.
 * @return Borrowed pointer until the next lnv_ui_set_fonts, or NULL: the fonts of the system.
 * @ownership Retained by `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvFontCollection *lnv_ui_fonts(const LnvUi *ui);

/**
 * The text style that is in effect on `node`: fontFamily, fontSize, fontWeight, fontStyle, lang, letterSpacing and
 * fontFeatures, its own or inherited, and `foreground` as the color.
 * When one of them changes, `measure` is called again, but not `property_changed` if the value is inherited. So ask here in
 * `measure`, and make layouts again when the key is another one.
 * @param out_key  may be NULL. Changes with everything that a kept layout depends on: the fields above except the color,
 *                 the fonts of the UI, and pixels per DIP. Never 0.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY (all but the
 *         font features is there).
 * @ownership The strings and features in `*out_style` are borrowed until the UI is changed or updated.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_text_style(const LnvUi *ui, LnvNode node, LnvTextStyle *out_style, uint64_t *out_key);

/**
 * Pixels per DIP where `node` is shown; windows on different monitors can differ. A change measures everything again.
 * @return > 0; 1 if `node` is invalid or on a wrong thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API float lnv_node_content_scale(const LnvUi *ui, LnvNode node);

/**
 * The time of the current frame, or between two frames that of the last one, on the clock of lnv_widget_set_timer and
 * LnvUiEvent.timestamp_ns.
 * @return Nanoseconds; 0 before the first frame or on a wrong thread.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API int64_t lnv_ui_time_ns(const LnvUi *ui);

/**
 * Look up a token in the theme that is in effect on `node`. What the class gives as default rules (LnvWidgetClassDesc)
 * follows the theme by itself; this is for colors that are not properties.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Pointers in `*out_value` are borrowed until the UI is changed or updated.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_theme_token(const LnvUi *ui, LnvNode node, const char *name, LnvValue *out_value);

/**
 * Put text on the clipboard of the system, through LnvUiHostServices.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the host has no clipboard), LNV_ERR_PRECONDITION (layout,
 *         draw, semantics), LNV_ERR_WRONG_THREAD, or what the host returns.
 * @ownership Copies `utf8`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_clipboard_text(LnvUi *ui, const char *utf8);

/**
 * Append the text on the clipboard of the system to `io_text`; nothing if there is none.
 * @return As lnv_ui_set_clipboard_text, and LNV_ERR_OUT_OF_MEMORY.
 * @ownership `io_text` belongs to the caller.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_get_clipboard_text(LnvUi *ui, LnvStrBuf *io_text);

/**
 * LnvWidgetClassDesc.user of `widget`, or of the nearest class above it that has one. For bindings to other languages, whose
 * callbacks are the same functions for all classes.
 * @return Borrowed pointer, or NULL.
 * @ownership Owned by the application, which keeps it alive longer than `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void *lnv_ui_widget_user(const LnvUi *ui, LnvWidgetClassId widget);
```

### 6.3 说明

- **键值 `out_key`**：对内容做散列（家族名和语言的字节、字号、字重……），不用内部的字符串编号，因为编号会被收回再用。没有它，每个控件都要自己记七个字段再逐个比较。
- **继承来的字体变了不调用 `property_changed`**：保持现状。改成调用会让已有的控件多收到它没见过的调用。`measure` 一定会再来（`ui_theme.c:1700` 附近标了 `MEASURE`），所以在 `measure` 里问就够了，写进头注释和指南。
- **字体特性**：内部表内存不足时，特性要存在调用方给的地方（`ui_text_ext.c:316-327`）。公开接口不露出这件事：这时返回 `LNV_ERR_OUT_OF_MEMORY`，其余字段照填。
- **剪贴板**只有文字，和 `LnvUiHostServices` 一致。图片和文件走 `RFC-0040` 的接口。
- **什么时候能调**：剪贴板的两个不能在布局、绘制、读屏的回调里调，其余的到处都能调。属性改了、还没有 `lnv_ui_update` 之前，`lnv_node_text_style` 给的可能还是原来的样式。

## 7. 默认样子

### 7.1 现状

内置控件的样子写在内置主题里。应用的控件只能自己造一个主题叠上去，应用在深浅色切换时还要重做一遍。类型规则会被派生类继承（`ui_theme.c:1255`），这一点文档没写。

### 7.2 接口

用 §5.3 的 `default_rules`、`default_rule_count`，类型是现成的 `LnvStyleRule`：

```c
static const LnvStyleSetter hex_box[] = {
    {.property = "background", .token = "color.surface"},
    {.property = "borderBrush", .token = "color.border"},
    {.property = "borderThickness", .token = "border.thin"},
    {.property = "cornerRadius", .token = "radius.sm"},
    {.property = "fontFamily", .token = "font.mono", .value = {.type = LNV_VALUE_STRING, .u.str = {"monospace", 9}}},
    {.property = "selectionColor", .token = "color.list.selected"},
};
static const LnvStyleSetter hex_focused[] = {{.property = "borderBrush", .token = "color.focusRing"}};
static const LnvStyleRule hex_rules[] = {
    {.setters = hex_box, .setter_count = 6},
    {.states = LNV_STATE_FOCUSED, .setters = hex_focused, .setter_count = 1},
};
```

规则：

1. `widget` 写 NULL 或自己的类名，指这个类和它的派生类。写别的类名返回 `LNV_ERR_INVALID_ARGUMENT`。
2. 登记时检查属性名、值的类型，错了就登记失败，文字里有属性名，而且什么都不留下。这个类没有、又不能继承的属性也是错误：设了没有任何作用，多半是写错了名字。令牌不能在登记时查，因为还不知道用哪个主题。
3. 令牌在**节点生效的主题**里找，所以深浅色、高对比度、强调色都自动跟着变。
4. 主题里没有这个令牌：用同一条里的 `value`；`value` 也没有就跳过，每个主题记一次警告。令牌在、类型却和属性不合（例如主题把 `radius.md` 写成了颜色），当作没有。主题规则里两个都写时现在只看令牌，不变。

### 7.3 和主题谁说了算

现在的次序是三层：类型规则、样式类规则、状态规则，后一层盖过前一层；同一层里排在后面的盖过前面的（`ui_theme.c:1254-1284`）。默认规则插进同样的三层，在每一层里、对每个属性：

- 主题里只要有一条规则**写到这个类**（或它的派生类），或者写了样式类，并设了这个属性，就照主题算。
- 否则默认规则盖过主题写给它的基类或所有控件的规则。

第二条是必需的。否则从 `Panel` 派生的控件，自己的默认背景永远输给内置主题给 `Panel` 写的那条。

状态仍然是上面一层：主题只写了 `HexView` 的边框颜色时，默认规则的 `:focused` 边框在有焦点时照样生效。应用主题叠在内置主题上时，现在就是这样，保持一致。要全改就把 `HexView:focused` 也写上。

父类和子类都带默认规则时，子类的盖过父类的。

### 7.4 实现要点

- 默认规则随类复制，跟着主题一起编译，缓存键本来就有登记表的版本（`ui_theme.c:989`）。没有默认规则的程序，编译主题时只多一次判断。
- 每个属性每一层多记一个位：“主题专门写过”。

## 8. 读屏

### 8.1 通知变化

```c
#define LNV_SEM_CHANGE_NAME      0x01u /* name or description */
#define LNV_SEM_CHANGE_VALUE     0x02u /* value or value_text */
#define LNV_SEM_CHANGE_TEXT_SEL  0x04u /* text_sel_start, text_sel_end; only for sub_id 0 */
#define LNV_SEM_CHANGE_STRUCTURE 0x08u /* virtual children have come, gone or moved */

/**
 * Tell assistive technology that what the semantic callbacks of `node` answer has changed; call it after the change. The UI finds
 * out by itself only about the focus, the state of the node, its built-in properties, scrolling, and properties of the class with
 * LNV_PROP_AFFECTS_SEMANTICS, for which it says LNV_SEM_CHANGE_VALUE. Costs next to nothing while nobody listens; several calls in
 * a frame are one event. Does nothing in measure, draw and semantics but log an error.
 * @param sub_id   0 = the widget itself, else one of its virtual children.
 * @param changes  LNV_SEM_CHANGE_*; unknown bits are ignored.
 * @return none. Ignores stale handles.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_node_semantics_changed(LnvUi *ui, LnvNode node, uint32_t sub_id, uint32_t changes);

/**
 * The same for states that `semantics` or `semantic_info` report by themselves, such as a row that is selected now.
 * LNV_STATE_* of the node are reported by the UI.
 * @param changed_states  the LNV_SEM_STATE_* that are different now from before; the UI asks for what they are.
 * @return none. Ignores stale handles, parts that are not there, and nodes whose `init` is not done: the UI cannot ask them yet.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_node_semantic_states_changed(LnvUi *ui, LnvNode node, uint32_t sub_id, uint32_t changed_states);
```

内部通知函数已经有了（`ui_semantics.c:1607-1700`），这里只分派。状态单独一个函数，因为系统要知道**哪一个**状态变了：事件里带新旧两个值，Windows 的桥接按两者的差别逐项上报（`a11y_win32.cpp:2785`），两个相同时内部函数直接不发（`ui_semantics.c:1631`）。控件说出变了哪几位，旧值由新值反推。同一帧里说几次（例如先选中、又展开），变过的位合起来报一次；说了两次的位也算变过，因为中间那一下读屏可能已经问过。

任何时候都能调，`arrange` 里也行；`measure`、`draw` 和读屏的回调里不行，只记一条错误。不在的虚拟子节点、已经没有的节点，不出声地忽略。

`init` 全部做完以前（包括子类的），以及 `init` 失败以后，框架不问这个控件任何读屏的回调：它的状态还没有。所以在 `init` 里报告状态变了不发事件，这时读屏手里也还没有这个节点（2026-12-26 审查后定）。

带 `LNV_PROP_AFFECTS_SEMANTICS` 的自定义属性改变时，自动发一次 `VALUE`。现在什么也不发，标志等于没用（`ui_props.c:25` 只标脏）。

### 8.2 隐藏内部节点

`Node` 新属性 `accessibleHidden`，枚举：

| 值 | 含义 |
|---|---|
| `none`（默认） | 照常 |
| `self` | 这个节点不出现，它的子节点上移 |
| `subtree` | 这个节点和里面的全部不出现 |

- 机制已有：内部标志 `LNV_UI_NODE_FLAG_FRAME` 就是 `self`（`ui_semantics.c:213`，`FontPicker` 在用）。它还会让 Tab 跳过，新属性不管 Tab。
- 有键盘焦点的节点始终出现，否则读屏用户会丢失位置。它在一个 `subtree` 里时，出现在最外面那个隐藏节点的位置；它自己的虚拟子节点跟着出现，它真的子节点仍然不出现。焦点进来和离开时，各发一次结构变化。
- 隐藏的节点连同它的虚拟子节点一起隐藏，指针下面也找不到。名字、值、状态、选区、结构、实时播报区的变化都不发；应用自己调 `lnv_ui_semantic_announce` 的照发。先发了变化、同一帧里又隐藏的，也不发。
- 从隐藏变成显示：先发一次结构变化，之后才有它的名字、值、状态。隐藏期间变过的不补发，读屏反正要重新问。
- 窗口的根节点始终在：`subtree` 藏的是它里面的内容，`self` 对它没有作用。弹出层有自己的根，不跟着打开它的节点一起隐藏。
- 样式规则和默认规则也能设它；它不影响绘制和命中测试。
- 盲测报告建议的是布尔值，也就是只有 `self`。装饰性的一整块（图表里的几十个小节点）要逐个设，所以建议用枚举（§16.2 第 3 条）。

### 8.3 虚拟子节点编号只有 32 位

不改宽。编号最后要变成系统的东西，Windows 的 `RuntimeId` 就是一串 32 位整数，里面一个是它（`a11y_win32.cpp:1631-1644`）。改成 64 位要动公开的 `LnvSemanticId`，而 Windows 那一边仍然只能拆成两个数。

也不需要：编号只要求**同时存在的子节点**之间不同，而控件只报告看得见的那几十个。规定写法：

```c
/* rows in view never collide: they are fewer than 2^31 - 1 */
static uint32_t row_id(uint64_t row) { return (uint32_t)(row % 0x7FFFFFFFu) + 1u; }
/* back from an id: the row in view that has it */
static uint64_t row_of(const HexView *s, uint32_t id)
{
    uint64_t first = s->first_row, base = first % 0x7FFFFFFFu;
    return first + ((uint64_t)(id - 1u) + 0x7FFFFFFFu - base) % 0x7FFFFFFFu;
}
```

`0x80000000` 以上留给单元格、按钮等别的东西。

`row_count`、`row_index`、`set_size`、`pos_in_set` 也是 32 位：放不下时填 0（“不知道”），把真正的位置写进名字，例如“地址 0x1F4000000”。改 `ui.h` 里 `sub_id` 的注释，把“同一个东西跨帧要同一个编号”改成“在它看得见的期间”。

### 8.4 可勾选标志（`LNV_SEM_FLAG_CHECKABLE`，`KI-351`）

```c
#define LNV_SEM_FLAG_CHECKABLE 0x20u /* Button or menu item that can be checked, whether currently checked or not; roles like CheckBox and Switch need not set it */
```

- 仅靠 `LNV_SEM_STATE_CHECKED` 无法区分“普通按钮”与“当前未勾选的可勾选按钮/菜单项”。`LNV_SEM_FLAG_CHECKABLE` 表示按钮（`LNV_ROLE_BUTTON`）或菜单项（`LNV_ROLE_MENU_ITEM`）支持勾选切换，与当前是否勾选无关；`CheckBox`、`Switch`、`Radio` 等角色本身已表达可勾选，不需要设此位。
- 内置控件：`ToolBar` 按命令的 `checkable` 置位；`MenuItem`（含 `MenuBar` 与 `ToolBar` 溢出菜单创建的菜单项）按 `LNV_PROP_CHECKABLE` 或所绑定命令的 `checkable` 置位；自绘控件在 `semantic_info` 回调里按需置 `io_info->flags |= LNV_SEM_FLAG_CHECKABLE`。
- 各平台读屏映射：
  - **Windows（UIA）**：`LNV_ROLE_BUTTON` 与 `LNV_ROLE_MENU_ITEM` 带 `LNV_SEM_FLAG_CHECKABLE`（或 `CHECKED`/`MIXED`）时暴露 `UIA_TogglePatternId`（`IToggleProvider`，未勾时报 `ToggleState_Off`）。
  - **macOS（AppKit `NSAccessibility`）**：可勾选的 `LNV_ROLE_BUTTON` 报 `NSAccessibilityCheckBoxRole` + `NSAccessibilityToggleSubrole`（`AXToggle`），`accessibilityValue` 报 `@0` / `@1` / `@2` 并在状态变化时发 `NSAccessibilityValueChangedNotification`。`AXMenuItem` 在现代 `NSAccessibilityProtocol` 中没有“未勾选但可勾选”的对应属性（仍报 `NSAccessibilityMenuItemRole`）。
  - **iOS（UIKit）**：iOS 17 及以上，可勾选的 `LNV_ROLE_BUTTON` 与 `LNV_ROLE_MENU_ITEM` 加 `UIAccessibilityTraitToggleButton`，非 `MIXED` 时 `accessibilityValue` 报 `"0"` / `"1"`；iOS 17 以下无未勾选切换特征，沿用勾选时加 `UIAccessibilityTraitSelected`。
  - **Android（`AccessibilityNodeInfo`）**：快照设 `LNV_A11Y_CHECKABLE_`，桥接调 `setCheckable(true)`。
  - **Linux**：当前使用 `a11y_stub.c`，尚无 AT-SPI2 桥接。

## 9. `.lnvl` 认识自定义控件（2026-12-26 审定）

### 9.1 现状

- 语义检查可以换一张表：`LnvlSemaOptions.schema`（`lnvl_sema.h:460`）。运行时加载固定传内置的（`layout_doc.c:323`）。
- 实例化按名字查 `LnvUi`，自定义类已经能用。
- `layoutc`、`lnvl-ls` 只链接 `Lunivect::LayoutSyntax`，看不到 `LnvUi`。

所以要做的是：造一张“内置表加上应用的类”，运行时和离线工具各有办法拿到它。

### 9.2 选哪条路

| | 甲：加载时不检查不认识的控件 | 乙：手写 JSON，生成 C 的登记代码 | 丙：C 里登记，导出 JSON（**建议**） |
|---|---|---|---|
| 写错属性名 | 运行到那里才知道 | 编译期 | 编译期 |
| 事实来源 | — | JSON；应用的构建要跑 Python | C 代码，本来就要写 |
| 两边不一致 | — | 不会 | 靠一条测试发现（§9.4） |

`RFC-0011` §13 说过应用可以用 metagen 生成表。乙仍然可以走：文件格式相同，两边都认。

### 9.3 接口（`layout.h`）

```c
/** The widgets that a layout may use: the built-in ones and those of an application. Immutable, reference-counted. */
typedef struct LnvLayoutSchema LnvLayoutSchema;

/**
 * Describe the widget classes that are registered in `ui` now, for LnvLayoutLoadDesc.schema. Classes that are registered
 * later are not in it: create another one.
 * What no layout can name is left out, with a line in the log for each: names that are not letters, digits and '_'; words of the
 * layout language; `Repeat`, `Slot` and the like; properties called `id`, `class`, `when`, `style` or `dataContext`; events that do
 * not begin with `on` and a capital letter, and properties that do; attached properties that are not called `Class.name`. If a class
 * is left out, the classes based on it have its properties and events as their own, and rules in a style sheet of the layout that
 * are for that class cannot be written, so they do not reach the classes based on it. A property that holds a node is known, but can
 * only be set in C: using it in a layout is LNVL3002.
 * Properties called `model` or `uses` are in it, but a layout cannot set them on its root node or on that of a component, and one
 * called `transition` cannot be in a style; the log has a line for each of these, too.
 * A property with LNV_PROP_INHERITS can be on any widget in a layout, for those below it, as in C.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (more than 65535 properties or events with those of the built-in
 *         widgets), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns 1 reference to `*out_schema`, which does not refer to `ui`, only to its context.
 * @thread owner-thread of `ui`
 * @stability experimental
 */
LNV_API LnvResult lnv_layout_schema_create(const LnvUi *ui, LnvLayoutSchema **out_schema);

/** @return None. @ownership Adds a reference; NULL is a no-op. @thread any-thread @stability experimental */
LNV_API void lnv_layout_schema_retain(LnvLayoutSchema *schema);
/** @return None. @ownership Releases a reference; NULL is a no-op. @thread any-thread @stability experimental */
LNV_API void lnv_layout_schema_release(LnvLayoutSchema *schema);

/**
 * Append the widgets that are not built in as JSON, for `layoutc --widgets` and `lnvl-ls --widgets`. The same classes give the same
 * bytes, in the order in which they were registered. Keep the file next to the layouts, and let a test of the application write it
 * again and compare, so that the two do not drift apart.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY; if it fails, `io_text` is as before.
 * @ownership `io_text` belongs to the caller.
 * @thread any-thread (`io_text` is unsynchronized)
 * @stability experimental
 */
LNV_API LnvResult lnv_layout_schema_write_json(const LnvLayoutSchema *schema, LnvStrBuf *io_text);
```

`LnvLayoutLoadDesc` 末尾：

```c
    LnvLayoutSchema     *schema;      /* the widgets that the layout may use; retained by the document; NULL = built-in only.
                                       * A compiled style sheet or theme needs it, too, if a rule sets an Enum or Flags property of a
                                       * widget of the application: without it the name of the value is looked up in the built-in
                                       * property of that name, so the value is left out, or it is ANOTHER one. The log says once for
                                       * each document that this can be. Anything else in a compiled layout is asked for in the
                                       * LnvUi (check with LNV_DESC_HAS). @stability experimental */
```

用法，后台线程加载也行：

```c
LnvLayoutSchema *schema = NULL;
LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
if (lnv_layout_schema_create(ui, &schema) == LNV_OK) {        /* on the UI thread, once, after registering */
    ld.schema = schema;
    r = lnv_layout_load_uri(ctx, "res://main.lnvl", &ld, &doc, &diags);
}
lnv_layout_schema_release(schema);                             /* the document has its own reference */
```

### 9.4 离线编译

```text
layoutc check ui/main.lnvl --widgets ui/widgets.json
layoutc build ui/main.lnvl --widgets ui/widgets.json -o main.lnvlb
```

`--widgets` 可以写多次（几个控件库），后面的文件可以用前面文件里的类作基类。`lnvl-ls` 有同样的参数，补全、悬停和检查就都认识。

文件长这样，字段是 `metadata/widgets/*.json` 的一个子集：

```json
{
  "format": 1,
  "widgets": [
    {
      "name": "HexView", "base": "ScrollArea", "content": "none", "focusable": true,
      "properties": [
        { "name": "bytesPerRow", "type": "Int32", "min": 1, "max": 64, "bindable": true },
        { "name": "readOnly", "type": "Bool", "bindable": true }
      ],
      "events": [ { "name": "onSelectionChange", "routing": "bubble" } ]
    }
  ]
}
```

这种文件是不可信输入。读的规则：

- 错误都写成 `文件:行: 原因`，JSON 本身不对的再加上列。一个文件有错就整个不要，前面的文件不受影响。
- `metadata/widgets/*.json` 有的键都收，用不上的忽略；别的键是错误，写错键名就能看出来。所以 metagen 的文件可以直接用：整个文件就是一个控件，没有 `format` 和 `widgets` 这一层也行。
- `format` 大于 1：`'format' is 2: a later version of Lunivect has written the file, this one knows 1`，不去管别的键。
- 重名（和内置的、同一个文件里的、前面文件里的）、基类找不到、写在后面、成环，各有各的错误。
- 两个应用类有同名的属性或事件，类型、取值名或路由却不同：错误，因为 `LnvUi` 里也登记不了。
- 上限：8 MiB、4096 个类、连内置的一共 65535 个属性或事件、一个属性 1024 个取值名（`Flags` 是 32 个）。

`layoutc` 碰到坏文件就不编译，返回 2。`lnvl-ls` 不停：标准错误和 `window/showMessage` 各说一次，用其余的文件和内置表接着工作。

文件提交到应用的仓库。防止过期的办法：应用自己的测试里导出一次，和提交的文件比，不同就失败并说怎么更新。例子（§12.2）里有这条测试，可以照抄。不在构建时运行程序来生成，因为交叉编译到 Android、iOS 时跑不了。

### 9.5 实现要点

1. 合并后的表放在 `src/layout/sema/`，只依赖 Core：把内置表的三个数组抄一份，后面接上应用的。约 25 KB 堆内存。`own_prop_start` 等是连续区间（`lnvl_schema.h:113`），追加天然满足。
2. 从 `LnvUi` 收集在 `src/layout/runtime/`，用一个内部的遍历函数（`src/ui/ui_class_list.h`，只有这一件事，已登记进 `check_repo.py` 允许的内部头）。登记表里每个类现在**没有记自己有哪些事件**，只进了全局表（`ui_registry.c:876-884`），要加一个数组。
3. JSON 读写用 Core 的 `core/json.h`。读的部分只给工具用，不进运行时。
4. 写死内置表的另外两处：样式里的枚举名（`layout_doc.c:858`），节点上的 `style` 问 `LnvUi`，主题和样式表的文档没有 `LnvUi` 可问，查文档带的表；“只收一个子节点”（`layout_runtime.c:3256`）改问 `LnvUi` 里登记的类。
5. `metadata_hash` 有应用的类时，在内置的散列后面接着算。增量检查的缓存按它区分（`lnvl_sema.c:2764`），所以必须变。`.lnvlb` 里的同一字段含义改成“编译时用的那张表”，加载时仍然不检查：属性按名字找，找不到会报错。
   从 `.lnvlb` 建主题时有一种情况按名字也会错：没有给 `schema`，规则里有应用的 `Enum`、`Flags`，属性名又和内置的相同而取值次序不同，就会按内置的次序得到另一个值。所以没有 `schema`、散列也不是内置表的，第一次要查取值名时在日志里说一行（每个文档一次），提示传 `LnvLayoutLoadDesc.schema`。值照旧查，因为换了 Lunivect 的版本散列也会不同。
6. 错误文字：
   - `LNVL3001` 不认识的名字，提示加一句：`if it is a widget of the application, pass LnvLayoutLoadDesc.schema, or --widgets to layoutc`。
   - 控件不认识时，不再对它的事件报 `LNVL3008`（`lnvl_sema.c:2013`）。
     表里已经有应用的类时换成：`if it is a widget of the application, register it before lnv_layout_schema_create, or export the file for --widgets again`。有相近的名字时先说 `did you mean 'HexView'?`。样式规则里不认识的控件也这样提示。
   - 实例化时类没有登记，现在只返回 `LNV_ERR_NOT_FOUND`。加文字：`widget 'HexView' is not registered in this UI`。事件没有登记时同样：`event 'onHexEdit' is not registered in this UI`。
7. `NodeRef` 在 `.lnvl` 里写不出来。应用的这种属性留在表里，带“只能在 C 里设”的标志，也写进 JSON；用到时报 `LNVL3002`：`property 'ruler' of 'HexView' can only be set in C`。补全里没有它，悬停会说明。别的类型都写得出来，图片是 `res "…"`。内置的只有 `MenuItem.submenu` 是这种类型，检查通过、运行时失败，见 `KI-2176`，不在这里修。
8. 名字在布局里写不出来的不进表，每个在日志里有一行，说是哪个类的什么、为什么：
   - 不是字母、数字和 `_`；语言的关键字；控件叫 `Repeat`、`Slot`、`Library`、`Component`、`StyleSheet`、`Theme`，或者和内置控件同名（那一组没有登记时可以这样）；
   - 属性叫 `id`、`class`、`when`、`style`、`dataContext`，或者以 `on` 加大写字母开头；取值名不是 UTF-8；
   - 事件不以 `on` 加大写字母开头；附加属性不是 `类名.名字`。

   属性叫 `model`、`uses`、`transition` 的留在表里，因为只在一处不能用：前两个写在布局或组件的根节点上是文档的字段，后一个写在 `style` 和规则里是过渡。日志里各说一行，写明是哪里。

   一个类不进表时，它的属性和事件算到派生类上，派生类的 `base` 是再上面的一个。布局里也就写不了给这个类的样式规则，派生类得不到它们。
9. 应用的类可以有一个属性和内置控件的同名、类型却不同，只要那个控件没有登记。所以只按名字查属性时（通配的样式规则、样式里的枚举名），先查应用的。
10. 范围在 `LnvUi` 里是 `float`。`Float` 的属性，表里存十进制最短的那个数（`0.1`，不是 `0.10000000149`），否则布局里写 `0.1` 会报超出范围。`Int32` 的属性存 `float` 本身的数，检查时也和 `LnvUi` 一样拿 `(float)` 以后的值去比：最短的数在 2^24 以上会比它小，`INT32_MAX` 会变成 `2147483600`。两种都能导出再读回，不变。
11. 命令行的工具共用 `tools/lnvl-widgets`，它只用 Core 和 `sema`。
12. 应用声明的可继承属性（`LNV_PROP_INHERITS`，不是附加属性）可以写在任何控件上，也可以写在它的 `style` 和给它的样式规则里，给下面的控件用：`{ Column; density = 2; { Meter; }; }`。C 里本来就能这样设。编辑器的补全在每个控件上都给出它。内置控件的可继承属性不变，仍然只能写在有它的控件上。

依赖不变：`sema` 只用 Core，`runtime` 用 UI（本来就有），UI 不知道 Layout。

### 9.6 不做

- 应用自己的状态名（`LnvStates` 高 16 位）在样式里用名字写：内置表里也没有这种名字。
- 应用自己的令牌的类型检查：主题文件里可以定义，和现在一样。

## 10. 小项

| 项目 | 做不做 | 理由和做法 |
|---|---|---|
| 请重新测量我 | 做 | `lnv_node_invalidate_layout`。盲测用一个假属性每次加一来代替 |
| 带编号、能取消的定时器 | 做 | 现在第二次请求会被丢掉（§2.1），两个用途就写不对 |
| 内部子节点 | 做 | 13 处内置代码在用 `lnv_uitree_attach_internal_`。不做就只能把内容模型改成 `single`，应用会往里塞东西 |
| 描述没填好时的错误 | 做 | 见 §10.2 |
| 主修饰键的判断 | 做 | 见 §10.3。不只是省事：编辑菜单送来的按键带的就是 `LNV_MOD_PRIMARY` |
| 编辑菜单的“复制”等送给自己写的控件 | 做，没有新接口 | 见 §10.3 |
| 描述的 `*_default()` | 只给有 `size` 的 `LnvWidgetClassDesc` | 其余三个没有 `size`，改成**清零就对**（§10.2），比再加三个函数好：静态表里也能用 |
| 类描述的 `user` | 做 | `lnv_ui_widget_user`（§6.2），给别的语言的绑定用 |
| 64 位整数属性 | **不做** | 要动值类型、绑定、动画、`.lnvl` 和 `.lnvlb`。盲测里只有数据长度需要，它本来就和数据回调一起用 C 函数设 |
| `LNV_TEXT_INPUT_ASCII` | **不做** | 没有找到每个平台都能保证的做法（没有逐个核实）。不要输入法的控件可以不开文字输入，只用 `KEY_DOWN`；指南写明什么时候用哪一种 |
| 继承的属性变了也调 `property_changed` | **不做** | §6.3 |
| 从子类调用父类的 `draw` | **不做** | 接在后面的类现在的用途是加行为。要画在上面时用一个内部子节点。以后加不影响已有接口 |

### 10.1 接口（`ui_custom.h`）

```c
/**
 * Measure, arrange and draw `node` again with the next update, although no property has changed: what it shows has another
 * size now. If only the picture is another one, lnv_node_invalidate_render is enough.
 * @return none. Ignores stale handles.
 * @ownership Borrows `ui`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API void lnv_node_invalidate_layout(LnvUi *ui, LnvNode node);

/** LNV_UI_EVENT_TIMER. @stability experimental */
typedef struct LnvTimerEventArgs {
    uint32_t id;                      /* of lnv_widget_set_timer; 0 = lnv_widget_request_timer */
} LnvTimerEventArgs;

#define LNV_WIDGET_TIMER_ID_MAX 0xFFFFu

/**
 * Send LNV_UI_EVENT_TIMER to `self->node` once, in the first frame at or after `time_ns` (lnv_ui_time_ns), which is
 * requested from the host. A timer of the same id that waits already is moved to `time_ns`, sooner or later. Timers with
 * other ids and that of lnv_widget_request_timer are not touched. Gone with the node.
 * In `event` return true only for ids of your own: a base class can have timers as well.
 * @param id  1 to LNV_WIDGET_TIMER_ID_MAX.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Borrows `self`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_widget_set_timer(const LnvWidgetSelf *self, uint32_t id, int64_t time_ns);

/** Cancel a timer of lnv_widget_set_timer; nothing if none waits. @return none. @ownership Borrows `self`.
 * @thread owner-thread @stability experimental */
LNV_API void lnv_widget_cancel_timer(const LnvWidgetSelf *self, uint32_t id);

/**
 * Add a child that is a part of the widget, usually in `init`: an editor, a button. It does not count as content, so a class
 * with LNV_CONTENT_NONE can have some, and the application can still give one child to a class with LNV_CONTENT_SINGLE. The
 * widget measures and arranges it like any other child, and finds it with lnv_node_first_child like any other. A part that is taken
 * out or given to another parent is a part no more. Set accessibleHidden if a screen reader should not find it. Not for classes that extend ListView, ScrollView, TabView, TableView or
 * TreeView, whose children are their rows, pages or content.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a cycle, the root of the UI, such a class), LNV_ERR_LIMIT_EXCEEDED (depth),
 *         LNV_ERR_PRECONDITION (layout, draw, semantics; an open popup, or the root of a window), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_WRONG_THREAD.
 * @ownership The child is destroyed with the widget.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_widget_append_internal(const LnvWidgetSelf *self, LnvNode child);

/**
 * The modifiers of an event for comparing: LNV_MOD_PRIMARY instead of Ctrl, or of Command on Apple systems, and without Caps
 * Lock and Num Lock. So `lnv_key_mods_normalize(k->mods) == (LNV_MOD_PRIMARY | LNV_MOD_SHIFT)` works everywhere.
 * @return LNV_MOD_*.
 * @ownership Pure function.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvKeyMods lnv_key_mods_normalize(LnvKeyMods mods);
```

`ui.h`：

```c
/** @return `size` set, the rest 0, which is a class without properties, children and state. @ownership Value return.
 * @thread any-thread @stability experimental */
LNV_INLINE LnvWidgetClassDesc lnv_widget_class_desc_default(void);
```

内部子节点要用掉一个节点标志位（空着的有三个），计数时不算它：`single` 的检查现在看 `child_count`（`ui_tree.c:1370`）。`lnv_node_first_child` 仍然会走到它，和内置控件现在一样。拿出来或者给了别的父节点，就不再是内部子节点；在同一个父节点里换位置仍然是。

接在 `ListView`、`ScrollView`、`TabView`、`TableView`、`TreeView` 后面的类不能用，返回 `LNV_ERR_INVALID_ARGUMENT`：它们的子节点就是行、页或者内容，内置代码会把多出来的那个也当成一行或一页。

`lnv_widget_request_timer` 的行为不变，文档改成推荐新的。`TIMER` 事件的 `args` 从 NULL 变成有值，老代码不看它。

### 10.2 描述没填好

三处现在只返回 `LNV_ERR_INVALID_ARGUMENT`，`lnv_context_last_error` 是空的：默认值不合范围或类型不对（`ui_registry.c:840`）、与已有属性同名时默认值不对（`:779-783`）、枚举名是 NULL（`:825`）。

1. **清零就是合理默认**（约定 §2.1 的要求）：
   - `min_value` 和 `max_value` 都是 0：没有范围。现在它们的含义是“只能是 0”，没有人会要。
   - `default_value.type` 是 0：这个类型的零值（枚举第 0 个、空字符串、透明色）。零值不在范围里时仍然报错，文字见下。
     和已有属性同名时，沿用那个属性原来的默认值。
   - `state_align` 是 0：按最大对齐。现在是错误。
2. **剩下的错误都有文字**，写出类、属性、原因和收到的值：

```text
lnv_ui_register_widget: 'HexView': default of property 'bytesPerRow' is 0, not within 1 to 64
lnv_ui_register_widget: 'HexView': property 'mode' is an Enum, but value_names[2] is NULL
lnv_ui_register_widget: LnvWidgetClassDesc.size is 0; use lnv_widget_class_desc_default()
lnv_node_get: property 149 'bytesPerRow' (of HexView) does not apply to Panel
```

3. 类名、属性名不是标识符的（`.lnvl` 里写不出来）：登记照样成功，记一条警告。现在不检查，拒绝会伤到已有程序。
4. `ui.h` 的注释让人用 `INFINITY`、`NaN`，却没有包含 `<math.h>`。加上。

### 10.3 主修饰键和编辑菜单

菜单项的 `COPY`、`PASTE` 等角色，现在只给有焦点的 `TextField`、`TextArea`：造一个带 `LNV_MOD_PRIMARY` 的 `KEY_DOWN`，直接交给它的 `event`（`widget_menu_bar.c:330-361`）。自己写的控件收不到，只会执行命令。读代码得出：macOS 上菜单里有“拷贝”时，Command+C 走的是菜单，控件连按键也收不到，也就没法复制。

改法：有焦点的是自己写的控件、有 `event` 回调时，同样送这个按键。返回 `true` 就是接了；返回 `false` 照旧执行命令。不加接口，因为控件本来就要处理 Ctrl+C。

“自己写的控件”指这个节点的类或它的某个基类是应用的类、而且自己填了 `event`。只给 `Button` 加了几个属性的类不算，和以前一样只执行命令。

菜单项什么时候能点：

| 有焦点的是 | 作用域里有命令 | 没有命令 |
|---|---|---|
| `TextField`、`TextArea` | 总是能点（不变） | 总是能点（不变） |
| 自己写的控件 | 看命令：不可用就是灰的，控件也不会被问 | 能点 |
| 别的 | 看命令（不变） | 灰的（不变） |

自己写的控件现在有没有东西可复制，不问它就不知道，所以不能像文字框那样总是能点：应用明确把命令设成不可用，就该是灰的，现有的程序也不变。菜单里的“拷贝”绑着一个应用自己管的命令、而它常常不可用时，在控件上另绑一个同名的命令：作用域近的先找到，由它决定能不能点。

这个按键的 `mods` 是 `LNV_MOD_PRIMARY` 而不是 Ctrl 或 Command，所以自己写 `#ifdef __APPLE__` 的控件会认不出，要用 `lnv_key_mods_normalize`。

## 11. 走查：四个控件

### 11.1 HexView

只写和本文有关的部分。

```c
enum { TIMER_BLINK = 1 };

static LnvMeasureResult on_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    HexView *s = (HexView *)self->state;
    LnvTextStyle style;
    LnvMeasureResult r;
    uint64_t key;
    if (lnv_node_text_style(self->ui, self->node, &style, &key) == LNV_OK && key != s->text_key) {
        s->text_key = key;
        build_glyphs(s, lnv_ui_text_engine(self->ui), lnv_ui_fonts(self->ui), &style,
                     lnv_node_content_scale(self->ui, self->node));          /* sets row_h and cell */
    }
    r.size = lnv_vec2(lnv_clampf(line_width(s), c.min_width, c.max_width),
                      lnv_clampf(16.0f * s->row_h, c.min_height, c.max_height));
    r.baseline = NAN;
    return r;
}

static void on_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    HexView *s = (HexView *)self->state;
    LnvScrollContent c = lnv_scroll_content_default();
    c.area = lnv_rect(box.x, box.y + s->row_h, box.w, fmaxf(0.0f, box.h - s->row_h)); /* the column numbers stay */
    c.width = (double)line_width(s);
    c.height = (double)s->rows * (double)s->row_h;
    (void)lnv_scroll_area_set_content(self->ui, self->node, &c, NULL);
}

static void on_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    HexView *s = (HexView *)self->state;
    LnvScrollState sc = lnv_scroll_state_init();
    uint64_t row;
    (void)bounds;                                                             /* background and border are drawn already */
    (void)lnv_scroll_area_state(self->ui, self->node, &sc);
    draw_column_numbers(self, canvas, sc.view.x - (float)sc.x);
    lnv_canvas_push_clip_rect(canvas, sc.view);
    for (row = sc.y > 0.0 ? (uint64_t)(sc.y / (double)s->row_h) : 0u; row < s->rows; ++row) {
        const float y = sc.view.y + (float)((double)row * (double)s->row_h - sc.y);
        if (y >= sc.view.y + sc.view.h) break;
        draw_row(self, canvas, row, sc.view.x - (float)sc.x, y);
    }
    lnv_canvas_pop(canvas);
}

static void select_to(const LnvWidgetSelf *self, HexView *s, LnvVec2 at)
{
    s->caret = byte_at_point(self, s, at);
    lnv_node_invalidate_render(self->ui, self->node);
    lnv_node_semantics_changed(self->ui, self->node, 0u, LNV_SEM_CHANGE_VALUE | LNV_SEM_CHANGE_TEXT_SEL);
}

static bool on_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    HexView *s = (HexView *)self->state;
    switch (e->type) {
    case LNV_UI_EVENT_POINTER_DOWN:     /* of a finger: only when it was tapped or held, not when it scrolls */
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        s->drag = lnv_node_capture_pointer(self->ui, self->node, e->input->u.pointer.pointer_id) == LNV_OK;
        s->drag_at = e->position;
        s->anchor = byte_at_point(self, s, s->drag_at);
        select_to(self, s, s->drag_at);
        return true;
    case LNV_UI_EVENT_POINTER_MOVE:
        if (!s->drag) return false;
        s->drag_at = e->position;
        select_to(self, s, s->drag_at);
        (void)lnv_scroll_area_follow_pointer(self->ui, self->node, e);
        return true;
    case LNV_UI_EVENT_SCROLL:           /* the content went on under the pointer */
        if (e->target.id == self->node.id && s->drag) select_to(self, s, s->drag_at);
        return false;
    case LNV_UI_EVENT_POINTER_UP:
    case LNV_UI_EVENT_POINTER_CANCEL: s->drag = false; return true;
    case LNV_UI_EVENT_KEY_DOWN: return on_key(self, s, &e->input->u.key);
    case LNV_UI_EVENT_TIMER:
        if (((const LnvTimerEventArgs *)e->args)->id != TIMER_BLINK) return false;
        s->caret_shown = !s->caret_shown;
        lnv_node_invalidate_render(self->ui, self->node);
        (void)lnv_widget_set_timer(self, TIMER_BLINK, lnv_ui_time_ns(self->ui) + 500 * LNV_NS_PER_MS);
        return true;
    default: return false;
    }
}

static bool on_key(const LnvWidgetSelf *self, HexView *s, const LnvKeyEventData *k)
{
    if (lnv_key_mods_normalize(k->mods) == LNV_MOD_PRIMARY && k->key == (LnvKey)'c') {
        char *text = selection_as_text(self, s);                              /* at most 1 MiB */
        const bool ok = text != NULL && lnv_ui_set_clipboard_text(self->ui, text) == LNV_OK;
        free_text(self, text);
        return ok;
    }
    if (!move_caret(s, k)) return false;
    (void)lnv_scroll_area_reveal(self->ui, self->node, NAN, (double)(s->caret / s->per_row) * (double)s->row_h, 0.0,
                                 (double)s->row_h, LNV_LIST_SCROLL_NEAREST, false);
    return true;
}

LnvResult hex_view_register(LnvUi *ui)
{
    static LnvWidgetCallbacks cb;                                             /* must outlive the UI */
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvResult r = lnv_ui_register_widget_scroll_area(ui);
    if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    cb = lnv_widget_callbacks_init();
    cb.measure = on_measure;
    cb.arrange = on_arrange;
    cb.draw = on_draw;
    cb.event = on_event;
    d.name = "HexView";
    d.base = "ScrollArea";
    d.focusable = true;
    d.callbacks = &cb;
    d.state_size = sizeof(HexView);
    d.properties = hex_properties;
    d.property_count = LNV_ARRAY_COUNT(hex_properties);
    d.default_rules = hex_rules;
    d.default_rule_count = 2u;
    return lnv_ui_register_widget(ui, &d, NULL);
}
```

绕路去了哪里：

| 盲测里的绕路 | 行 | 现在 | 约剩 |
|---|---|---|---|
| 空节点类、内嵌 `ScrollView`、两套位置换算、猜是不是在拖滑块、150 ms 后对齐 | 147 | 没有了，`on_arrange` 里 5 行 | 15 |
| 触摸拖动、滑行、长按 | 48 | 没有了，用鼠标的那段代码（§4.5） | 0 |
| 自己造主题、颜色退路 | 47 | 默认规则的表 | 12 |
| 鼠标选择、拖出边缘自动滚动 | 71 | 一次 `follow_pointer`，加一个 `SCROLL` 分支 | 40 |
| 定时器分派 | 27 | 编号 | 6 |
| 取字体、猜像素比、摆字形 | 81 | 摆字形还在（见下） | 60 |
| 应用交文本引擎、字体、剪贴板；平台判断；假属性；给别人看见的内部节点 | 约 45 | 没有了 | 5 |
| 合计 | 466 | | 138 |

约少 320 行，是按盲测报告的分类估的，不是量的。

### 11.2 终端

```c
/* term->first: how many lines have been thrown away since the start; term->count: lines kept, with the screen */
c.y = (double)term->first * line_h;
c.height = (double)term->count * line_h;
c.flags = LNV_SCROLL_STICK_BOTTOM;
```

- **新输出**：在底部时跟着走，往上翻看时不动。丢掉旧行时 `y` 变大，画面不动。一行代码都不用写。
- **程序自己要鼠标**（vim、tmux）：`event` 里先接滚轮，返回 `true`。
- **全屏程序**：内容高度就是屏幕高度，自然没有滚动条。
- **窗口大小变了要告诉对面的进程**：在 `arrange` 里算行列数，用 `lnv_ui_post` 发出去。已有。
- **每秒几千行输出**：应用自己攒着，每帧调用一次 `lnv_node_invalidate_layout`。
- **缺的**：等宽格子里画字。汉字占两格，缺字时换的字体宽度不对，每格一种颜色，现在只能自己拆 `LnvGlyphRun` 再摆。HexView 那 60 行、终端、反汇编、代码编辑器都要这个。另写一份 RFC，见 §16.2 第 5 条。

### 11.3 时间轴

左边轨道名、上面刻度不动，中间横竖都能滚，横向可缩放。

```c
c.area = lnv_rect(box.x + HEADER_W, box.y + RULER_H, box.w - HEADER_W, box.h - RULER_H);
c.width = tl->seconds * tl->px_per_s;                /* 24 h at 48000 px/s is 4.1e9 */
c.height = (double)tl->tracks * TRACK_H;
c.flags = LNV_SCROLL_WHEEL_SIDEWAYS;

/* in event: Ctrl + wheel zooms, and what is under the pointer stays there */
case LNV_UI_EVENT_POINTER_WHEEL: {
    const LnvPointerEventData *p = &e->input->u.pointer;
    LnvScrollState sc = lnv_scroll_state_init();
    double at, second;
    if (lnv_key_mods_normalize(p->mods) != LNV_MOD_PRIMARY) return false;      /* ScrollArea scrolls */
    (void)lnv_scroll_area_state(self->ui, self->node, &sc);
    at = (double)(e->position.x - sc.view.x);
    second = (sc.x + at) / tl->px_per_s;
    tl->px_per_s = clamp_zoom(tl->px_per_s * pow(1.1, (double)p->wheel_y));
    set_content(self);                                                         /* the same as in arrange */
    (void)lnv_scroll_area_scroll_to(self->ui, self->node, second * tl->px_per_s - at, NAN, false);
    return true;
}
```

- **两步之间不闪**：`set_content` 不发事件、不画，紧接着 `scroll_to` 定下最后的位置。
- **播放头跟随**：每帧一个定时器，出了视口就 `reveal`。
- **把片段拖到边上**：`follow_pointer`。
- **手指拖片段的边**：`touch_drag` 在边上返回 `LNV_TOUCH_DRAG_X`，别处返回 0，于是手指照样能滚。没有这个回调就做不到，这是走查补出来的。
- **两个控件一起滚**（刻度单独成一个控件时）：一个的 `onScroll` 里对另一个 `scroll_to(…, false)`。位置没变不发事件，所以不会来回响应。
- **捏合**：`LNV_UI_EVENT_PINCH` 已有，写法同上，用 `center` 和 `scale`；`BEGIN` 时返回 `true` 就接管那两根手指。Windows 的触控板现在不报告捏合（`RFC-0025` §8.3）。
- **缺的**：没有。

### 11.4 节点图

两个方向自由平移，不要滚动条。

```c
/* defaults of the class, with the names of ScrollArea's own properties */
{.name = "scrollBarVisibility", .type = LNV_VALUE_ENUM, .value_names = visibility_names, .value_name_count = 3,
 .default_value = {.type = LNV_VALUE_ENUM, .u.bits = 2u /* never */}},

/* arrange: all nodes, and a view more on each side, so that every node can be moved to the middle */
c.x = g->bounds_x0 * g->zoom - box.w;
c.y = g->bounds_y0 * g->zoom - box.h;
c.width = (g->bounds_x1 - g->bounds_x0) * g->zoom + 2.0 * box.w;
c.height = (g->bounds_y1 - g->bounds_y0) * g->zoom + 2.0 * box.h;

/* event: panning with the middle button; `grab` is the content under the pointer when it went down */
(void)lnv_scroll_area_scroll_to(self->ui, self->node, g->grab_x - (double)(e->position.x - sc.view.x),
                                g->grab_y - (double)(e->position.y - sc.view.y), false);
```

- **负坐标**：`x`、`y` 可以是负数。节点拖到更左边，范围跟着变，别的不动。
- **触控板**两个方向一起滚、惯性、Ctrl+滚轮和捏合缩放：同时间轴。
- **手指**：按在节点上拖节点，按在空白处平移。`touch_drag` 在节点和接口上返回两个方向。
- **节点里有真的控件**（下拉框、输入框）：内容模型 `multiple`，`arrange` 里按 `state.x` 摆。滚动时会再调 `arrange`（§4.6）。
- **缩放时里面的控件跟着变大**：把它们放进一个内部子节点，缩放时设它的 `transform`。点击位置会自动换算。没有试过，实现时要验证文字是否清楚。
- **几千个节点**：自己画，只给正在编辑的那个建真的控件。
- **缺的**：连线用现有的路径函数。没有别的。

## 12. 文档

### 12.1 指南新的一章：`docs/guides/07-custom-widgets.md`

照盲测报告建议的 15 步：先选做法、最小的类、一帧里发生什么、坐标、属性和事件、写字、主题、输入、滚动和很大的内容、剪贴板和命令和右键菜单、读屏、基类、在 `.lnvl` 里用、测试、检查清单。

每一步给出能编译的代码。CI 会把指南里的 C 段落按 C 和 C++ 各编一遍，所以段落里不用指定初始化器，或标明不参加编译。

报告列的“没有写，只能实测”都要写进去，至少：

- `measure`、`arrange` 用内容框（已减去内边距和边框），`draw` 的 `bounds` 是边框框，背景和边框已画好。
- 类的 `event` 在目标和冒泡阶段调用，在应用的处理器**之前**（`ui_events.c:483-503`），预览阶段不调用。返回 `true` 后应用的处理器收不到。
- §3.3 的那张表。什么会引起下一帧。
- 派生类继承什么、不继承什么：属性、主题规则、没填的回调继承；角色、可获得焦点、内容模型不继承。
- 和内置属性、事件同名时得到内置的编号，类型和枚举名必须一致。
- 读屏回调什么时候被问，返回的字符串要活到下一次同样的调用。
- 打字用 `TEXT_INPUT`，快捷键和移动用 `KEY_DOWN`；十六进制输入不要输入法时怎么办。
- 事件的 `timestamp_ns`：合成的 `SCROLL`、`TIMER` 有时间，`FOCUS_GAINED` 是 0。

### 12.2 例子和测试宿主

| 放在哪里 | 内容 |
|---|---|
| `examples/custom-widget/` | 一个完整控件，420 行以内（2026-12-27 从 300 行放宽：不删读屏、拖出边缘接着选、全部移动键）：1000 万行的日志列表，自己画，能选择、复制、按键、读屏，用在 `.lnvl` 里。`widgets.json` 和检查它的那条测试 |
| `examples/widget-test-host/` | 盲测用的 `host.c`、`host.h`（287 行加头文件）：没有窗口，送输入，跑一帧，存图，查泄漏，问要不要下一帧。加上触摸、滚轮单位、两张图比较 |

两个都进 CI 并运行，不需要显示器，和 `embed-ui` 一样（`examples/CMakeLists.txt:84-98`）。`host` 不进库，应用拷走用。

### 12.3 令牌表由工具生成

`metagen` 生成 `docs/api/theme-tokens.md` 和 `SKILL.md` 第 10 节的表：名字、类型、用途、三套主题里的值，现在 45 个。主题的元数据里令牌只有名字、类型和值，要给每个补一句用途，缺了就让 `metagen` 报错。

### 12.4 要改的错误

行号已按 `238ec3629` 核对。

| 位置 | 改成 |
|---|---|
| `docs/layout/01-layout-language.md:99`、`:109` | 写明自定义控件要给 `schema` 或 `--widgets` |
| 同文件 `:62`、`:124`、`:150` | `color.textMuted`、`color.accent`、`color.accentHover` |
| 同文件 `:62`、`:152`、`:167` | `foreground`、`visibility` |
| `SKILL.md:15` | 有 `size` 的描述用 `*_default()`，没有的清零 |
| `ui.h:418` | 写明哪些合成事件有时间 |
| `ui.h:1390` | `Tooltip` |
| `ui.h:1392` | 加 `CommandPalette`、`MenuBar`，13 个 |
| `metagen.py:1292` 的分组表 | 加 `ToolBar`、`StatusBar`、`CommandPalette`、`MenuBar`；登记函数和这张表不一致时让检查失败 |
| `docs/guides/03-ui-and-themes.md:3`、`:18` | 加 `LNV_WIDGETS_PRO`，个数由工具生成 |
| 同文件 `:178` | 加上怎样通知变化 |
| `ui.h` 语义回调的注释 | 何时调用、字符串活多久、行和格子的上下级 |
| `docs/architecture/12-build-test-release.md`、SDK 打包 | 把指南引用到的 `examples/` 一起放进 SDK |

头文件里 `RFC-0011 §6.2` 这样的注释对外面的人没有用，但它们是仓库内部的线索，不删。新写的注释不靠它们也能看懂。

## 13. 体积

x64、MSVC 发布版，代码加只读数据，都是估计。参照：`ui_scrollbar.c` 525 行 9.9 KB（`RFC-0040` §12）。

| 部分 | 谁会带上 | 预算 |
|---|---|---|
| 登记：派生规则、串起来的调用、默认规则、错误文字 | 每个有界面的程序 | 2.2 KB |
| 定时器编号、隐藏节点、`touch_drag`、内部移动量改 `double` | 同上 | 0.6 KB |
| `ScrollArea`，含自动滚动 | 调用了它的登记函数的程序 | 3.5 KB |
| §6、§8、§10 的函数 | 各自只在被调用时 | 合计 1.5 KB |
| 布局：`schema` 字段、错误文字 | 用布局的程序 | 0.3 KB |
| `lnv_layout_schema_create` | 只在被调用时 | 2 KB |
| `lnv_layout_schema_write_json` | 同上 | 1.5 KB |
| 读 JSON | 只有 `layoutc`、`lnvl-ls` | 3 KB |

**不用就不带**：没有用本文任何东西的程序最多多 3 KB。靠三件事：`ScrollArea` 有自己的登记函数，不在组里（§4.4）；读写 JSON 在单独的源文件；登记代码不直接引用 `ScrollArea` 的表。PR 1 在链接映射检查里加一项：`hello-ui` 里不能出现 `lnv_uiarea_`，`layout-demo` 里不能出现写 JSON 的函数。

内存：每个类多约 60 字节；每个 `ScrollArea` 节点约 200 字节；`LnvUiNode_` 不变。`schema` 约 25 KB，只在创建后。

每个 PR 附体积增量，超出要说明原因。`RFC-0040` 的估计低了约三倍，所以 PR 1 写完登记部分就先量一次。

**PR 1 量到的**（x64、MSVC 发布版、静态链接）：没有用 `ScrollArea` 的 `hello-ui.exe` 多 2 560 字节，前两行合计的预算是 2.8 KB；登记那部分单独是 512 字节，因为检查和错误文字只从 `lnv_ui_register_widget` 走到，没有自己的控件类的程序不带。`ScrollArea` 自己是 15 608 字节，估的是 3.5 KB：代码 12 496，错误文字 1 048，异常表和函数表 2 064。估计时只算了平移和滚动条，没有算粘在末尾、滚到可见、读屏、滚到子节点和每个函数的参数检查。只有注册了它的程序才带。

**PR 2 量到的**：`hello-ui.exe` 再多 1 024 字节，两部分合计 3 584，比上面的 3 KB 多 512。`layout-demo.exe` 也是多 1 024。按链接映射算，内容多了 1 884 字节（代码 1 392，异常表 492），文件大小按 512 对齐。§6、§8、§10 的函数一个也没有进来，`check_drag_zero_link.py` 加了这一项。

| 部分 | 字节 |
|---|---|
| 读屏 `ui_semantics.c`：`accessibleHidden` 的判断、有焦点的节点照样出现、焦点进出时的结构变化、隐藏的不发事件 | +1 840 |
| 编辑菜单 `widget_menu_bar.c`（§10.3） | +240 |
| 内部子节点 `ui_tree.c`（§10.1） | +224 |
| `accessibleHidden` 的属性表 `widget_tables.c` | +152 |
| `ui_events.c`、`ui_registry.c` | 各 +64 |
| 编译主题 `ui_theme.c`：加了默认规则，但一个大函数拆开后重复的代码没了 | −864 |
| 其余几个文件 | −112 |

每个目标文件的数是从链接映射里减出来的，合计和文件大小差在对齐上。

多出来的都在读屏。估计时把隐藏节点当成“内部标志 `FRAME` 已经有了，换成属性就行”，没有算另外三件事：`subtree` 要往上一直找到根；有焦点的节点在哪里出现；隐藏的不发事件而出现、消失要发。读屏正确比 512 字节重要，所以接受。

**PR 3 量到的**：`hello-ui.exe` 一个字节没有多。读 `.lnvl` 而没有自己的控件的 `layout-demo.exe` 多 1 536，内容是 1 452（代码 976，文字和常量 392，异常表和函数表 76，其他 8），估的是 0.3 KB：

| 部分 | 字节 |
|---|---|
| “不认识的控件”和“只能在 C 里设”两个函数，哪些属性每个控件都能有，和检查里新的文字 | 800 |
| 检查里其余的改动：样式块、部件名冲突、增量检查 | 176 |
| 只按名字查属性，先查应用的（§9.5 第 9 条） | 192 |
| 运行时：登记的类收几个子节点、样式的取值名问 `LnvUi`、`schema` 的引用计数、旧大小、“没有登记”的文字 | 192 |
| 异常表、函数表和零碎 | 92 |

估计时只想到了字段。释放 `schema` 的代码不在里面，由创建时记下的函数做。

调用了 `lnv_layout_schema_create` 的程序再多 10 240，估的是 2 KB；再调用 `lnv_layout_schema_write_json` 又多 5 632，估的是 1.5 KB。是在 `layout-demo` 里加上这两个调用量的：

| 部分 | `schema_create` | `write_json` |
|---|---|---|
| 收集：读类、属性、事件，把写不出来的基类并掉 | 2 912 | 32 |
| 合并的表：复制、追加、散列 | 2 736 | |
| 名字能不能写：判断、每种原因的文字、日志 | 2 176 | |
| 小数取最短的写法 | 272 | |
| 写 JSON：自己的部分 | 216 | 1 960 |
| Core 的 JSON 写出 | | 2 892 |
| Core 的动态数组和内存池里别人没用到的函数 | 544 | |
| 异常表和函数表 | 992 | 664 |

前一个估计漏了名字检查和散列，后一个漏了 Core 的 JSON 写出。`write_json` 只在应用的测试里调用，发布的程序不带。用编译好的 `.lnvlb`、样式里又没有自己的枚举名时，连 `schema_create` 也不需要。`check_drag_zero_link.py` 加了两项：造 `schema` 的函数，和读写 JSON 的函数。

## 14. 测试

### 14.1 单元测试

| 部分 | 用例 |
|---|---|
| 滚动 | 和同样内容的 `ListView` 逐帧对照：滚轮、平滑、拖滑块、翻页、手指、滑行、回弹。手指：轻点、长按再拖、内容不够滚动、`touch_drag` 的两个方向 |
| 很大的内容 | 高 1e12 和 1e13：开头、中间、末尾各走一像素，画出的位置恰好差一像素；滑块拖到底正好到底；100%、150%、175% |
| 起点 | 负坐标；`y` 变大时画面不动、滚动不断；内容变短；`STICK_BOTTOM` 在底部和不在底部 |
| 布局里 | classic 滚动条出现使宽度变小、内容变高、再调用一次，能停下来；第一次排列前的 `scroll_to` |
| 时机 | §3.3 的表逐格检查：不该调的返回 `PRECONDITION` 而且什么也没变 |
| 事件里被销毁 | `onScroll`、`TIMER`、`init` 里销毁自己或父节点，接在后面的父类和子类都要对 |
| 派生 | §5.3 的四种情况；三层派生；每一层 `init` 失败；`state_align` 不同；六个开放的类各一个派生类，滚动和换位置和原来的一样；填满回调的派生类行为不变 |
| 老程序 | 用旧的 `LnvWidgetClassDesc`、`LnvWidgetCallbacks`、`LnvLayoutLoadDesc` 大小登记和加载 |
| 默认规则 | §7.3 每条规则；切换深浅色；子树有自己的主题；令牌不存在；基类规则排在后面 |
| 读屏 | 每种变化各发一次、合并；`accessibleHidden` 三个值；有焦点的不隐藏，在 `subtree` 里失去焦点；从隐藏变成显示；滚动停下后只发一次结构变化；Windows 上用真的 UI Automation 客户端核对事件和内容 |
| `.lnvl` | 有和没有 `schema`；写错属性名、事件名、枚举；主题文件里的规则；`.lnvlb` 往返；导出、读回、再导出逐字节相同 |
| 错误文字 | 每条登记错误都查 `lnv_context_last_error` 不为空，而且含属性名 |

渲染：`ScrollArea` 一张 Golden，三套主题。默认规则一张：一个窗口的三部分各用一套主题。

### 14.2 模糊测试

- `fuzz_widgets_json`：`--widgets` 的文件是不可信输入。上限 8 MiB、4096 个类、65535 个属性。
- `fuzz_layout_sema_inc` 加一张带自定义类的表。

### 14.3 验收：再做一次盲测

换一个没看过源码的 AI，给同样的任务、新的文档和 SDK。目标：

1. 10 条全部做到，包括 `.lnvl`。
2. 控件行数少 300 行以上（上次 1418 行）。
3. 不需要探针程序。

没做到的写成 KI，修完再把接口标成 `stable`。读屏和真触摸屏盲测测不了，另外人工各走一遍。

## 15. 实现顺序

| PR | 内容 | 完成标准 | 依赖 |
|---|---|---|---|
| 1 | §4 滚动、§5 派生、§10.2 错误文字，类描述的全部新字段 | §14.1 前八行和“错误文字”；`KI-318`、`KI-329` 关闭；体积先量后写；链接检查 | PR #500 |
| 2 | §6 能问到的、§7 默认规则、§8 读屏、§10 其余 | §14.1 对应的行；Golden；Windows 上用读屏软件走一遍 | 1（类描述的字段） |
| 3 | §9 `.lnvl`：运行时、`layoutc`、`lnvl-ls` | §14.1 对应的行；§14.2；`player-demo` 不变 | 1（事件的记录） |
| 4 | §12 指南、例子、测试宿主、令牌表、改错误 | 例子在 Windows、Linux 的 CI 上编译并运行；§14.3 的盲测 | 1、2、3 |

2 和 3 可以同时做。每个 PR 都要：头注释齐全、`check_abi.py` 通过、更新 `docs/status/parity/qt6.md` 和 `feature-matrix.md`、`CHANGELOG.md`、附体积增量。macOS 写 `implemented (untested on macOS)`，直到每周那次跑过。

## 16. 决定、开放问题、没有核实

### 16.1 起草时定下的

1. 新函数放 `ui_custom.h`，参数用 `(ui, node)`（§3.1、§6.1）。
2. 内容的起点可以不是 0，代替“修正位置”的接口（§4.5）。
3. 没有 `scrollOffset` 属性，`onScroll` 的参数仍是 `float`（§4.5）。
4. 键盘滚动由控件自己做，和 `ScrollView` 一致（§4.5）。
5. 默认规则和主题共用“类型、样式类、状态”三层（§7.3）。
6. 虚拟子节点编号不改宽（§8.3）。
7. 清零的属性描述是合理的，不再加三个 `*_default()`（§10.2）。

### 16.2 审定时定下的（2026-12-26）

1. **滚动用基类 `ScrollArea`**，不用 `LnvScroller` 对象，也不在类描述里放开关（§4.2）。一个控件只有一个滚动区；要两个就拆成两个控件。
2. **派生**：默认拒绝，写 `LNV_WIDGET_CLASS_EXTENDS_BASE` 才接在父类后面（§5.3）。1.0 开放 `ScrollArea`、`ScrollView`、`ListView`、`TreeView`、`TableView`、`TabView`；文字框不开放。实现时又加了三条，见开头。
3. **隐藏节点**：`accessibleHidden` 用枚举 `none` / `self` / `subtree`（§8.2）。以后把布尔改成枚举会破坏兼容。
4. **新回调 `touch_drag`**（§4.4）：做。没有它，时间轴和节点图里手指拖不动东西。
5. **等宽格子画字**（§11.2）：另写一份 RFC，在第二次盲测之后。盲测会说明没有它还有多难；接口只加不改，不影响这里的任何东西。（2026-12-27：盲测以后定在 §17.6。）
6. **`.lnvl` 的描述文件**：由 C 代码导出、提交进应用的仓库、用测试防过期（§9.4），不在构建时生成。
7. **64 位整数属性**：1.0 不做（§10）。

### 16.3 没有核实

1. §11.1 的行数、§13 的体积：估计。
2. macOS 上菜单截走 Command+C：读代码得出，没有在 macOS 上试（§10.3）。菜单项变灰的时候，Command+C 是到控件，还是也被菜单吃掉，也没有核实。
3. 派生类配 `lnv_list_view_set_model` 会写坏内存：读代码得出，没有运行（§2.2）。
4. 节点图里用 `transform` 放大真的控件，文字是否清楚（§11.4）。
5. 每帧一次 `lnv_node_invalidate_layout` 在大界面里要多久（终端，§11.2）。要量；不行就加一个只重新排列的。
6. Qt、WPF、GTK、Flutter 的做法来自官方文档，没有写程序试。
7. “只输入 ASCII”在各平台的输入法接口里能不能做到（§10）。
8. 数字 0043 没有被占用：只查了 2026-12-26 远端的 `main` 和分支名。

## 17. 盲测以后补的（2026-12-27 审定）

任务 `T5-UI-14`。第二次盲测（2026-12-27，只给 SDK，没看过源码）十条全部做到，1092 行，写了 3 个探针；同一天照指南重写的一份是 747 行，没有探针。两份各自卡住的地方一样：行放在哪里、读屏的行、换字号时跳走、滚动条占多宽、一个字符一个字符地画。盲测还查出仓库自己的例子 `LogView` 有两处错：在第 4 999 992 行把字号从 14 改成 16，跳到第 4 523 802 行；1.5 倍缩放时行距一行 28 像素、一行 29 像素。每个写这类控件的人都会犯，所以由核心来做。

本节是对 §4、§6、§7、§8 的补充；有冲突时以本节为准。§16.2 第 5 条（等宽格子另写一份 RFC）改成 §17.6。

### 17.1 等高的行

内容是许多一样高的行时，控件只说行高和行数。

```c
typedef struct LnvScrollContent {
    /* ... 到 height 为止不变 ... */
    /* Added on 2026-12-27; lnv_scroll_content_default sets them. */
    double at_x, at_y;                /* §17.2. NAN: the position stays */
    double at_row;                    /* the same as a row, in place of at_y */
    double row_height;                /* > 0: the content is rows, one below the other, from y on, and `height` is not read.
                                       * Rounded to whole pixels, at least one */
    uint64_t row_count;
} LnvScrollContent;

typedef struct LnvScrollState {
    /* ... 到 max_y 为止不变 ... */
    double row_height;                /* rounded; 0: the content is not rows */
    uint64_t row_count;
    uint64_t first_row;               /* the first one in view */
    float first_row_y;                /* its top, local to the node; above view.y if a part of it is cut off */
    uint32_t rows_in_view;            /* with those that are cut off */
} LnvScrollState;

/* Where a row is, local to the node, as wide as the view. It may be out of view. */
LNV_INLINE LnvRect lnv_scroll_row_rect(const LnvScrollState *state, uint64_t row);
LNV_INLINE bool lnv_scroll_row_in_view(const LnvScrollState *state, uint64_t row);
/* The row at `y` (local to the node), or beside the rows in view the nearest of them. False: `y` is on none. */
LNV_INLINE bool lnv_scroll_row_at(const LnvScrollState *state, float y, uint64_t *out_row);
```

三个查询都从 `LnvScrollState` 里算，不问 `LnvUi`，所以 `draw`、`event`、读屏的回调里都能用，也不占库的体积。画一屏是这样：

```c
LnvScrollState st = lnv_scroll_state_init();
uint32_t i;
if (lnv_scroll_area_state(self->ui, self->node, &st) != LNV_OK) return;
for (i = 0u; i < st.rows_in_view; ++i) {
    const LnvRect r = lnv_scroll_row_rect(&st, st.first_row + i);
    /* draw line st.first_row + i in r */
}
```

规则：

1. **取整由核心做**：行高乘像素比，四舍五入到整数个像素，至少 1 个，再除回来。控件从 `LnvScrollState.row_height` 拿到取整后的；`lnv_scroll_area_set_content` 返回以后就能问，`arrange` 里也行。每一行的上边都在整像素上，每一行的像素数都一样。
2. 高度是行数乘取整后的行高。一共 1e11 行、1e13 DIP 时，行的位置仍然准到像素：先算行号的差，再乘行高。
3. **行高变了（换字号、换缩放）时，原来视口最上面的那一行还在最上面**，那一行被切掉的比例也不变。控件什么也不用写。正往一个地方去的动画，目标跟着换算。停在末尾而又写了 `LNV_SCROLL_STICK_BOTTOM` 的，还停在末尾。
4. 只有行数变了：位置不动。每行的项数变了（十六进制的 `bytesPerRow`）时，行号的意思变了，只有控件知道停在哪里，用 `at_row` 说（§17.2）。
5. `row_height` 是 0（还没有字体）和 `row_count` 是 0 都不是错误：没有行。行高是负数或不是有限的数是错误。
6. `lnv_scroll_row_at` 夹到**看得见的**第一行和最后一行，不是内容的头尾：拖动选择时，指针在视口外面，选到边上那一行，其余的等内容滚过来。点在行上返回真；在行外面（内容比视口短，点了空的地方）返回假，同时仍给出最近的一行。没有行时返回假，行号是 0。
7. 横向的位置不变：内容的 x 画在 `view.x - (float)x`。
7a. 内容从 `y` 开始，`y` 也取到整像素，否则没有一行在整像素上。只是取整的结果变了（换缩放），原来那一行还在原处。

**露出一行**（2026-12-27 加，架构师批准）。写法是 `lnv_scroll_area_reveal`，只是说行号：

```c
LNV_API LnvResult lnv_scroll_area_reveal_row(LnvUi *ui, LnvNode node, uint64_t row, double x, double width,
                                             LnvListScrollAlign align, bool animate);
```

为什么要它：把盲测的十六进制查看器改用这一节的接口时，写接口的人自己把行号乘上了 `LnvGlyphCell.height`，那是 `float`，1.5 倍时 1 TB 的末尾差了 2600 行。行怎样取整、内容从哪里开始，是核心的事，控件不必知道。

- 行号超出最后一行，就是最后一行（`UINT64_MAX` 是末尾）：数据正好变短时不用先问。
- 还没有行时（没有布局过、没有字体、没有数据）记下来，有了行就滚过去，没有动画，不发 `onScroll`。最后一次说的算数，之后的 `lnv_scroll_area_scroll_to`、`lnv_scroll_area_reveal` 也盖过它。`at_*` 盖不过：还没有行，就没有什么位置要保住，控件第一次 `arrange` 顺手写的 `at_row = 0` 不该把应用要看的那一行冲掉（改盲测的 `hex_view.c` 时真的发生了）。盲测 2.7 就卡在这里。
- `x`、`width` 是这一行里要露出的部分，`x` 是 NAN 时横向不动。
- 内容不是行时返回 `LNV_ERR_INVALID_ARGUMENT`。
- `LnvScrollState` 里内容的起点就是 `min_x`、`min_y`，不另加字段，写进注释。

**读屏的行**。`LnvWidgetCallbacks` 末尾加三个回调，只给以 `ScrollArea` 为基类的类：

```c
/* What a screen reader hears of a row in view. The UI has filled in the role (LNV_ROLE_LIST_ITEM), bounds_dip, the position
 * among all rows (pos_in_set, set_size, row_index) and LNV_SEM_ACTION_SCROLL_INTO_VIEW, which it does itself. Fill in the name,
 * and what is different: states, actions, another role. */
LnvResult (*semantic_row)(const LnvWidgetSelf *self, uint64_t row, LnvSemanticInfo *io_info);
/* Do one of the actions that `semantic_row` has said. */
LnvResult (*semantic_row_action)(const LnvWidgetSelf *self, uint64_t row, uint32_t action, const LnvValue *arg);
/* The row that a screen reader is at when the widget has the focus: that of the caret. UINT64_MAX: none. */
uint64_t (*semantic_focused_row)(const LnvWidgetSelf *self);
```

8. 写了 `semantic_row`、而且内容是行，核心就把看得见的每一行做成一个虚拟子节点：编号、顺序、范围、按坐标找、滚到可见、焦点。编号是 `lnv_scroll_row_id(row)`，即 §8.3 的 `row % 0x7FFFFFFF + 1`；控件要用它说“这一行的状态变了”。
9. 焦点：`semantic_focused_row` 说的那一行只要看不见，焦点就在控件自己身上。控件不用判断。
10. 控件还可以有别的部分（光标所在的一个字节、一个格子）：照旧写 `semantic_virtual_children`、`semantic_info`、`semantic_action`、`semantic_focused_sub_id`、`semantic_hit_test_sub_id`，编号从 `LNV_SCROLL_PART_ID`（0x80000000）起，下面的都是行的。它们排在行的后面。按坐标找和焦点都先问控件自己的，答 0 才轮到行。自己的部分说有焦点、而 `semantic_info` 说没有它（`LNV_ERR_NOT_FOUND`）时，当作 0，所以“看不见的部分没有焦点”只要在 `semantic_info` 里判断一次。
11. 看得见的行换了（滚动停下、换字号、`at_*`、行数变了），核心发一次结构变化。内容变了而行没变，控件自己说，和以前一样。
12. 有 `semantic_row` 而基类不是 `ScrollArea` 的类，登记失败，写明原因。
13. 范围里的 x 从视口左边起；`semantic_row` 可以把行号栏也算进去。按坐标找时，视口左边的行号栏算这一行，右边的（滚动条）不算；行上面盖着别的控件（一个编辑框）时找到的是那个控件。

`semantic_focused_sub_id` 的部分要不要自己写 `LNV_SEM_STATE_FOCUSED`：不要。平台那一层问的是 `lnv_ui_semantic_focused`。

### 17.2 在 `arrange` 里说停在哪里

`at_x`、`at_y`：这次调用以后，视口左上角（`contentInsets` 里面）是内容的哪一点。`at_row`：最上面是第几行，可以有小数，12.5 是第 12 行的中间；行高由核心取整，用行号说就不必先知道取整后的数。

1. 默认 NAN：不动。±INFINITY 是头和尾。夹到范围内。`at_row` 不是 NAN 时不看 `at_y`；内容不是行时不看 `at_row`。
2. 不发 `onScroll`，和 `lnv_scroll_area_set_content` 别的改动一样。
3. 那个方向上正在进行的动画停下；手指还按着的接着拖。
4. 同一次 `arrange` 里第二次调用（为滚动条重排）可以不再写，位置仍是第一次说的，夹到新的范围里。
5. 第一次布局之前 `lnv_scroll_area_scroll_to` 记下的位置让给它：控件在 `arrange` 里说的是最后算数的。
6. 用途：第一次布局就停在第 n 行；折行变了以后停在同一段；以指针为中心缩放时，在 `event` 里一次说清大小和位置。

一定要用 `lnv_scroll_content_default()` 填：全清零的结构说的是“停在 0”。

### 17.3 内容框在整像素上

`lnv_scroll_area_set_content` 把 `area` 的四条边取到整像素，`view` 的左上角和每一行就总在整像素上。右边、下边有占位置的滚动条时不一定：它厚 8 DIP，1.1、1.3333 倍时不是整数个像素；行不受影响（2026-12-27 审查后改正，原来写的是 `view` 总是整像素）。正好半个像素时往里收：1.5 倍时 1 DIP 的边框占 1.5 个像素、画成 2 个，往里收才不会盖住它。这样 `view` 会比给的 `area` 最多小一个像素；内容放得进给的 `area` 就不滚动、不出滚动条，否则按内容量大小的控件在 1.5 倍时总能横着滚一个像素。`KI-2178` 里内置控件的那一半见那一条。

### 17.4 默认样子

`lnv_ui_register_widget_scroll_area` 给 `ScrollArea` 带上默认规则（§7）：

| 状态 | 属性 | 令牌 |
|---|---|---|
| | `background` | `color.surface` |
| | `borderBrush` | `color.border` |
| | `borderThickness` | `border.thin` |
| | `cornerRadius` | `radius.sm` |
| `FOCUSED` | `borderBrush` | `color.focusRing` |

前四条和 `ListView` 在内置主题里的一样。最后一条和 `TextField` 一样：`ListView` 用键盘到达时画一圈焦点框，那是它自己画的；以 `ScrollArea` 为基类的多半有光标，和文字框同类。派生类的规则盖过它们，主题里写了类名的规则盖过派生类的（§7.3 不变）。

滚动条默认仍是浮层，`ListView` 默认是 `classic`；要一样就在自己的规则里写 `scrollBarStyle`，指南给出那一条。

### 17.5 滚动条占多宽，排一段文字

```c
/* How much of `area` a classic scrollbar takes when there is one; 0 if the bars float over the content or are never shown.
 * For `measure`, which cannot know yet whether there will be one. */
LNV_API float lnv_scroll_area_bar_width(const LnvUi *ui, LnvNode node);

/* Lay out text in the style that is in effect on the node: font, size, weight, language, features and foreground color.
 * max_width: DIP, wraps between words; 0: does not wrap. line_height: DIP; 0: as the font wants it. len: bytes, or SIZE_MAX.
 * The caller owns `*out_layout`, which is NULL after an error. */
LNV_API LnvResult lnv_widget_make_text(const LnvWidgetSelf *self, const char *utf8, size_t len, float max_width,
                                       float line_height, LnvTextLayout **out_layout);
```

`LnvTextLayoutDesc.line_height` 是字号的倍数，这里是 DIP：控件手里的是行高，这样不用自己除。多种样式、对齐、截断仍用 `lnv_text_layout_create`。

### 17.6 等宽的格子

终端、十六进制、反汇编、代码编辑都要：每个字符占整数个格子，每一格都在整像素上，一行里颜色随意变。

```c
/* Text in cells of one size, for terminals, hex and code: made from the font of a widget. */
typedef struct LnvGlyphGrid LnvGlyphGrid;

typedef struct LnvGlyphCell {         /* DIP, all of it whole pixels */
    float width, height;
    float baseline;                   /* from the top */
    float underline, underline_height;/* the top of an underline, from the top, and how high it is */
} LnvGlyphCell;

#define LNV_GLYPH_BOLD   0x1u
#define LNV_GLYPH_ITALIC 0x2u

/* Make the grid, or make it again if the font, the size or the pixels per DIP are others now; else this costs next to nothing.
 * Call it in `measure`, each time. `*io_grid` is NULL at first. */
LNV_API LnvResult lnv_glyph_grid_update(const LnvWidgetSelf *self, LnvGlyphGrid **io_grid);
LNV_API void lnv_glyph_grid_destroy(LnvGlyphGrid *grid);
LNV_API LnvGlyphCell lnv_glyph_grid_cell(const LnvGlyphGrid *grid);           /* zero for NULL */
/* Draw one line. `at`: the top left corner of its first cell. len: bytes, or SIZE_MAX. @return the columns that it takes, as
 * lnv_text_cell_width. */
LNV_API uint32_t lnv_glyph_grid_draw(LnvGlyphGrid *grid, LnvCanvas *canvas, LnvVec2 at, const char *utf8, size_t len,
                                     LnvColor8 color, uint32_t style);

/* text.h: the columns that `utf8` takes in a terminal (len: bytes, or SIZE_MAX): 2 for East Asian wide characters and emoji, 0 for
 * what combines with the character before and for control characters, else 1. It depends on Unicode only, never on a font. */
LNV_API uint32_t lnv_text_cell_width(const char *utf8, size_t len);
```

1. **格子的大小**：宽是 U+0020～U+007E 里最宽的前进量，取到最近的整像素；高是字体的上伸加下伸加行间距，往上取整。要更松就把行高写大，字画在行的中间。
2. **没有连字**：每个字（一个字素簇）单独排版，`<=>`、`fi` 不会连。阿拉伯文也不会连写，从左往右一格一个，和终端一样。
3. **字体里没有的字**从后备字体来，和普通文字同一套规则。
4. **一个字占几格**只看 Unicode，不看字体：East Asian Width 是 W 或 F 的占两格；表情占两格，由几个拼成的、国旗、普通字符后面有 U+FE0F 的也是；写在前一个字上下的组合记号占零格，写在旁边的（天城文的一部分元音记号）占一格，除非 Unicode 把它算作前一个字的延伸（Grapheme_Cluster_Break = Extend），例如 U+09BE、U+0BBE，那些占零格；控制字符、看不见的字符占零格，不画。含糊的（A 类）占一格。终端里跑的程序用自己的表算列，表的版本不同就会错位，这个问题每个终端都有。
5. **粗体、斜体**的格子和常规体一样大：格子只从常规体算，字按列放。字体没有粗体时由文字引擎合成。
6. 后备字体的字比它的格子窄或宽超过一个像素时放在中间；正好的从左边起。不缩小：宽一点的会伸进旁边的格子。
7. **缓存**：每个字排一次版，记下字形，最多 4096 个，满了全部清掉重来。画的时候不分配内存，除非遇到没见过的字。
8. **重建**：`lnv_glyph_grid_update` 自己比较 `lnv_node_text_style` 的 `key`，控件不用管。
9. 相邻的同一种字体的字合成一次 `lnv_canvas_draw_glyph_run`。一段一种颜色，一行几种颜色就调几次。
10. 不做：背景色、下划线、光标（控件用 `lnv_canvas_fill_rect` 画，数从 `LnvGlyphCell` 来）；画线字符 U+2500～U+257F 拼得严丝合缝（字形是什么样就画什么样，格子比字高时会有缝）；缩小太宽的字。

**速度**。200 列 × 60 行，全部写满（12 000 个字），每一帧都重画，只算 CPU 上 `lnv_ui_update` 加 `lnv_ui_draw` 的时间，**不含显卡画的时间**，取 300 帧里最短的一帧。2026-12-27 在 Windows 11、Core i7-14650HX（笔记本）、D3D11、Release 上用一个临时程序量的，不是基准工具的结果：

| | 独立显卡 | 软件设备（测试宿主） |
|---|---|---|
| 平常的终端：一行五段颜色 | 0.99 毫秒 | 2.2 毫秒 |
| 每一格一种颜色 | 1.17 毫秒 | 2.5 毫秒 |
| 一行一种颜色 | 0.95 毫秒 | 2.1 毫秒 |
| `TextArea` 写同样多的字 | 0.85 毫秒 | 2.1 毫秒 |
| 什么也不画的窗口 | 0.01 毫秒 | 0.05 毫秒 |

时间几乎都花在每个字形的矩形上，换颜色只加一两成；粗体、斜体、汉字差不多。

### 17.7 小的

1. 属性的值超出范围、类型不对时，`lnv_context_last_error` 说出是哪个属性、范围是多少，用登记时检查默认值的那一段文字。
2. 内置控件再登记一次仍返回 `LNV_ERR_ALREADY_EXISTS`，但不写日志，也不改 `lnv_context_last_error`：自定义控件登记自己的基类时，它本来就可能已经在了。
3. `LNV_WIDGET_TIMER_ID_MAX` 以内的定时器编号全归写控件的人，库里的类一个也不用。写进头文件。
4. 头文件写明：滚动条上的按下，`ScrollArea` 先拿走，类的 `event` 收不到。
5. 测试宿主加右键、按键的位置（`scancode`）、窗口失去和得到焦点；`host_close` 除了对象，还用 `LnvTrackingAllocator` 数没放掉的内存。
6. `examples/custom-widget/` 带自己的 `CMakeLists.txt`，和指南 7.2 的片段一致。`check_install_smoke.py` 解开打好的包，只用包里的东西编译它、跑它的测试。
7. **SDK 里的文档不指向包里没有的东西**：`package_sdk.py` 查每一个相对链接。指向的东西在包里，按包里的位置改写（`SKILL.md` 在 `docs/`）；是只有仓库才有的（RFC、ADR、状态、已知问题、源码、工具），改成指向仓库网页的链接；都不是，打包失败，列出全部断的。`schemas/`、`specs/`、指南引用的 `apps/` 因此也进包。
8. `SKILL.md` 第 6 节分成“用 Lunivect”和“开发 Lunivect”。

### 17.8 不做

选择、移动键不做成接口：参数会比代码还多。指南给一段能照抄的，对“许多行、每行若干项”都适用。

### 17.9 体积

| 部分 | 谁会带上 | 预算 |
|---|---|---|
| 三个回调、`ui_semantics.c` 里转给行的地方、错误文字 | 每个有界面的程序 | 0.3 KB |
| §17.1～§17.5 | 用了 `ScrollArea` 的程序 | 5 KB |
| §17.6 | 只在被调用时 | 8 KB |

**量到的**（2026-12-27，Windows x64 Release 静态库；程序的代码不变，只换库，各节实际大小之和，字节）：

| 程序 | 增加 | 预算 |
|---|---|---|
| 只有内置控件和自己画的控件（`widget-test-host`） | 404 | 0.3 KB |
| 加上 `lnv_app`（`hello-ui`） | 576 | 0.3 KB |
| 加上 `.lnvl` 和主题文件（`layout-demo`） | 688 | 0.3 KB |
| 用了 `ScrollArea`（改之前的 `LogView`） | 5 072，其中 404 是第一行的 | 5 KB |
| 再调用格子的四个函数 | 7 204 | 8 KB |
| 再调用 `lnv_widget_make_text` | 1 100 | — |
| 再调用 `lnv_scroll_area_reveal_row` | 916 | — |

**第一行的预算估低了**：0.3 KB（307 字节），实际多 97 到 381 字节，是估计的 1.3 到 2.2 倍，架构师接受。剩在两块：

1. 读屏的代码每次要先问“这个部分是不是一行”，约 0.3 KB。子节点、信息、动作、焦点、按坐标找五处都要问，这几处在每个有界面的程序里。开始时多 708 到 1 000 字节，后来把“是行时怎么做”全部挪进 `widget_scroll_area.c`，只剩问的那一句。再省就要在登记时替换类的回调，一个类就不再是它自己写的样子，查错更难，没有做。
2. 属性值不合要求时写明名字、值和范围的错误文字，约 0.2 KB。

### 17.10 测试

- 行：取整（1.0～3.0 倍）、换字号、换缩放、行数变、头尾、1e11 行、`contentInsets`、越界回弹、粘在末尾、动画途中换行高、同一次 `arrange` 里调用两次。
- 读屏：和一个照定义写的模型对照的随机测试，每一步比较子节点、每一个的范围和编号、焦点、按坐标找、动作；有和没有自己的部分各跑。
- `LogView` 先写两个会失败的测试：换字号还在原来那一行；1.5 倍时每行像素数一样。
- 格子：宽度表对照 Unicode 数据；粗体斜体同宽；后备字体；连字；缓存满了以后仍然对；像素比变了。
- 验收：第二次盲测的 `hex_view.c` 改用这些接口，它原来的 115 项测试仍然全过，记下少了多少行。

## 18. 第三次盲测以后补的（2026-12-27，已定案）

任务 `T5-UI-15`。第三次盲测（2026-12-27）只给 SDK，做一个节点图编辑器：13 条做到 12 条，2520 行，5 个探针。做不到的一条是拖动中换光标，那是库的错误（`KI-2203`）。它自己估计约 1430 行是每个这类控件都要重写的，最大的一块是平移、缩放和坐标换算（230 行），而且指南的例子照抄以后有四处不对：边缘会夹住，两指一边缩放一边拖会漂，离原点远了会抖，滑块长短随着平移变。

本节是对 §3、§4、§10 的补充；有冲突时以本节为准。画曲线和渐变的那一半（`lnv_canvas_stroke_curves`）在另一个任务里，不在这里。

### 18.1 能缩放的内容

图片查看器、时间轴、画布、地图、节点图都用它。以 `ScrollArea` 为基类，`arrange` 里把 `lnv_scroll_area_set_content` 换成 `lnv_scroll_area_set_zoom_content`，只此一处。**手势不用写代码**：哪些要，写在 `flags` 里，由 `ScrollArea` 处理。

```c
/* How far the content can be moved, along one axis. */
typedef uint32_t LnvZoomEnds;
#define LNV_ZOOM_ENDS_HARD   0u /* as with a text: nothing is seen beyond the ends. Content that is smaller than the view is at its beginning */
#define LNV_ZOOM_ENDS_CENTER 1u /* the same, but content that is smaller is in the middle: a picture */
#define LNV_ZOOM_ENDS_FREE   2u /* until only a little of it is in view, 48 DIP: a graph, a canvas */
#define LNV_ZOOM_ENDS_NONE   3u /* there are none, and no scroll bar: a map */

/* LnvZoomContent.flags, together with LNV_SCROLL_STICK_* and LNV_SCROLL_WHEEL_SIDEWAYS. */
#define LNV_ZOOM_X            0x00000100u /* what the user zooms: both, or for a timeline only X */
#define LNV_ZOOM_Y            0x00000200u
#define LNV_ZOOM_STICK_FIT    0x00000400u /* begins with all of the content in view, and keeps it so when the size or the content changes, until
                                           * somebody zooms or scrolls */
#define LNV_ZOOM_WHEEL        0x00001000u /* the wheel zooms. Without it, and always on a touchpad, it scrolls */
#define LNV_ZOOM_CTRL_WHEEL   0x00002000u /* the wheel with Ctrl, or Command, zooms. So does a pinch on a touchpad in Windows */
#define LNV_ZOOM_PINCH        0x00004000u /* two fingers zoom and move, on the screen and on a touchpad */
#define LNV_ZOOM_MIDDLE_DRAG  0x00008000u /* the middle button moves the content */
#define LNV_ZOOM_SPACE_DRAG   0x00010000u /* so does the left one while Space is held */
#define LNV_ZOOM_LEFT_DRAG    0x00020000u /* and the left one alone, where the class does not want the press: a map, a picture */

typedef struct LnvZoomContent {
    uint32_t size;
    uint32_t flags;
    LnvRect area;                       /* as in LnvScrollContent: local to the node. A ruler or a header is outside of it */
    double x, y, width, height;         /* all of the content in its own units, which are DIP at zoom 1. It may begin below 0.
                                         * With LNV_ZOOM_ENDS_NONE only lnv_scroll_area_zoom_to_show wants to know it */
    LnvZoomEnds ends_x, ends_y;
    double min_zoom, max_zoom;          /* > 0 */
    double min_zoom_y, max_zoom_y;      /* if they are others for Y; 0: the same */
    double fit_zoom;                    /* showing all of something does not make it larger than that */
    float fit_room;                     /* and leaves so much around it, DIP */
} LnvZoomContent;

/* flags: X, Y, CTRL_WHEEL, PINCH, MIDDLE_DRAG, SPACE_DRAG; ends HARD; zoom 0.1 to 10; fit_zoom 1, fit_room 24. */
LNV_INLINE LnvZoomContent lnv_zoom_content_default(void);

typedef struct LnvZoomState {
    uint32_t size;
    bool moving;                        /* a zoom is under way: an animation, or two fingers */
    bool panning;                       /* the user moves the content with a button; none of that comes to the class */
    LnvRect view;                       /* LnvScrollState.view */
    double x, y;                        /* what is at the top left corner of `view`, in the units of the content */
    double zoom_x, zoom_y;              /* DIP for one unit */
    /* For drawing: subtract the origin from everything, as doubles, and draw the rest as floats with `to_view`. That is exact however
     * far away it is. The origin is near the view and stays the same for a while: what has been worked out with it is good until it
     * is another one. */
    double origin_x, origin_y;
    LnvMat3 to_view;
} LnvZoomState;

LNV_INLINE LnvZoomState lnv_zoom_state_init(void);

/* A point of the content, local to the node; and back, for the pointer. */
LNV_INLINE LnvVec2 lnv_zoom_to_view(const LnvZoomState *state, double x, double y);
LNV_INLINE void lnv_zoom_from_view(const LnvZoomState *state, LnvVec2 local, double *out_x, double *out_y);
/* A part of the content, local to the node: for lnv_widget_arrange_child, for `bounds_dip`. */
LNV_INLINE LnvRect lnv_zoom_rect(const LnvZoomState *state, double x, double y, double width, double height);
LNV_INLINE bool lnv_zoom_in_view(const LnvZoomState *state, double x, double y, double width, double height);

/* In place of lnv_scroll_area_set_content, in `arrange`, each time. */
LNV_API LnvResult lnv_scroll_area_set_zoom_content(LnvUi *ui, LnvNode node, const LnvZoomContent *content, LnvRect *out_view);
/* Everywhere, also in `draw`. */
LNV_API LnvResult lnv_scroll_area_zoom_state(const LnvUi *ui, LnvNode node, LnvZoomState *io_state);

/* Zoom around a point, local to the node, which stays where it is; NAN: the middle of the view. 1.2 is a step closer, 1.0 leaves that
 * axis alone. While a zoom is under way it is about where that one goes. */
LNV_API LnvResult lnv_scroll_area_zoom_by(LnvUi *ui, LnvNode node, LnvVec2 at, double factor_x, double factor_y, bool animate);
/* Bring a point of the content to the middle of the view, with this zoom. NAN: x, y: what is there now; zoom: as it is. */
LNV_API LnvResult lnv_scroll_area_zoom_to(LnvUi *ui, LnvNode node, double x, double y, double zoom_x, double zoom_y, bool animate);
/* Show a part of the content, as large as there is room for; NAN: all of it. */
LNV_API LnvResult lnv_scroll_area_zoom_to_show(LnvUi *ui, LnvNode node, double x, double y, double width, double height, bool animate);
```

一个节点图因此是这样，没有一行事件代码：

```c
static void graph_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    const Graph *g = (const Graph *)self->state;
    LnvZoomContent c = lnv_zoom_content_default();
    c.flags |= LNV_ZOOM_WHEEL; /* an editor does not want STICK_FIT: see rule 16 */
    c.area = box;
    c.x = g->all.x0;
    c.y = g->all.y0;
    c.width = g->all.x1 - g->all.x0;
    c.height = g->all.y1 - g->all.y0;
    c.ends_x = c.ends_y = LNV_ZOOM_ENDS_FREE;
    (void)lnv_scroll_area_set_zoom_content(self->ui, self->node, &c, NULL);
}

static void graph_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const Graph *g = (const Graph *)self->state;
    LnvZoomState z = lnv_zoom_state_init();
    uint32_t i;
    LNV_UNUSED(bounds);
    if (lnv_scroll_area_zoom_state(self->ui, self->node, &z) != LNV_OK) return;
    lnv_canvas_push_clip_rect(canvas, z.view);
    lnv_canvas_push_transform(canvas, &z.to_view);
    for (i = 0u; i < g->count; ++i) {
        const GraphNode *n = &g->nodes[i];
        if (lnv_zoom_in_view(&z, n->x, n->y, n->w, n->h)) draw_node(self, canvas, n, (float)(n->x - z.origin_x), (float)(n->y - z.origin_y));
    }
    lnv_canvas_pop(canvas);
    lnv_canvas_pop(canvas);
}
```

时间轴另写 `c.flags = LNV_ZOOM_X | LNV_ZOOM_CTRL_WHEEL | LNV_ZOOM_PINCH | LNV_ZOOM_MIDDLE_DRAG`，一个单位是一秒，`area` 让开左边的轨道名和上面的刻度尺；刻度的横坐标用 `lnv_zoom_to_view`，和内容对得上。

规则：

1. **指针下面的点不动**。滚轮、两指、`zoom_by` 都是。位置和倍数是 `double`，只在画的时候取整，所以来回缩放多少次也不会偏。画出来的位置停着时取到整像素（线和字清楚），差不超过半个像素；缩放正在进行时不取整，否则整个画面会一帧一帧地抖。从不取整到取整最多差半个像素：动画的最后这半个像素跟着弹簧一起走完，不在停下的那一帧跳。每帧直接改一点倍数的（滑块），150 毫秒内再来一次就算接着走，停手以后才取整。
2. **边缘**。`FREE` 和 `NONE`：缩放时完全不夹，内容可以因此整个到视野外面；之后往外不能再推，往回可以。`HARD` 和 `CENTER`：缩小到露出边时，边贴着视口，这时指针下面的点会动。图片和时间轴要的正是这样（0 秒之前没有东西），所以由控件选，不强求“从不夹住”。什么时候选哪种写在指南里。
3. **滚动条**：长短只取决于内容、视口和倍数，不随平移变。`FREE` 时能去的范围是内容四周各加将近一屏，对同一个倍数是固定的；因为缩放出了这个范围的，滑块停在头上。`NONE` 没有滚动条，也不报滚动的百分比给读屏软件。
4. **谁先拿到输入**。和滚动条上的按下一样，这几样 `ScrollArea` 先拿走，`event` 收不到：中键（写了 `MIDDLE_DRAG`）、按着空格时的左键（写了 `SPACE_DRAG`），以及它们之后的移动和松开。控件自己正捕获着指针时（拖节点拖到一半）不拿。其余先到 `event`，返回 `false` 才轮到 `ScrollArea`：滚轮、两指、空格键、`LEFT_DRAG` 的左键。只管按在 `view` 里面的，标尺上的不算；中键按下不改变焦点；倍数已经到头时滚轮仍算用掉，不去滚外面的容器。
   - **里面有能滚动的**：不带 Ctrl、Command 的滚轮，从指针下面到这个控件之间只要有一个在滚轮的方向上能滚动，哪怕已经滚到头，这一格就不缩放，也不移动内容，照旧往外传（外面的页面可以接着滚）。否则把列表滚到头的人下一格就把整个画布缩小了。带 Ctrl、Command 的总是缩放。`TabView` 的标签条滚到头时不算（它不报自己能滚多远）。
   - **`LEFT_DRAG` 先问拖动**：移动超过拖动阈值才开始，之前仍是一次点击。那时先照平常的次序问 `onDragPrepare`、`onDragStart`，从指针下面问到这个控件自己为止；有人开始拖放、捕获了指针，或者把 `onDragStart` 当成处理了，就不平移。地图上的图钉、节点图里做成子节点的节点都靠这个。外面的不问：地图放在能拖的卡片里、能重排的列表行里时，左键拖的是地图。没有人要才平移；听到过那次按下的收到 `POINTER_CANCEL`，听到过 `onDragStart` 的收到 `onDragEnd`。
   滚轮写成缩放时，Shift+滚轮仍然横着滚。空格只在这个控件自己有焦点时算，在它里面的输入框里打空格不算；`ScrollArea` 只记下空格按着，**不当成已处理**，所以应用的快捷键（空格播放）照样收得到，两样冲突时由应用不写 `SPACE_DRAG`。
5. **拖着节点时滚轮照样缩放**，之后来 `SCROLL`，控件用 `lnv_zoom_from_view` 重新算指针下面是哪里。
6. **光标**：按着空格、或能用左键拖的地方，是张开的手（`LNV_CURSOR_GRAB`）；正在移动时是抓住的手。`LEFT_DRAG` 的那种由控件的 `cursor` 属性决定平时的样子。
7. **收得住**：松开、Esc、窗口失去焦点、控件被停用或销毁、指针被别人抢走，都结束移动，停在当时的位置，光标也恢复。窗口失去焦点时空格算松开，因为松开的那一下收不到。Esc 在平移中算用掉，之后到松开为止的移动谁也收不到。按着键时窗口被关掉，也结束：那一下松开不会再来。两根手指缩放到一半，控件被挪到别处、停用，或者去掉了 `LNV_ZOOM_PINCH`，结束的那一下它收不到，也照样停到整像素上。
8. **触摸屏**：一根手指仍然是滚动和滑行，但能缩放的内容可以斜着走。现在的 `ScrollArea` 一次只走一个方向（`ui_touch.c:575`），看文字那样是对的，看图不对。两根手指按中点移动，按间距缩放，两样同时。
9. **动画**：滚轮一格和 `animate` 用滚动那条弹簧（0.18 秒），`smoothScroll` 是假、减少动画、触控板、两指时立即到。动画中再滚一格，从当时的样子接着走，绕当时的指针。缩放和位置沿同一条直线走，所以绕着一点缩放时那一点从头到尾不动，“看全部”也不会先飞出去再回来。
10. **告诉控件**：位置或倍数变了就来 `LNV_UI_EVENT_SCROLL`，不管是谁改的。在 `arrange` 里变的（第一次布局、`STICK_FIT`、倍数超出新的范围）在下一帧来，所以控件在 `SCROLL` 里问一次倍数、发自己的 `onZoom` 就够，不用在 `arrange` 里想办法（§18.6）。`lnv_scroll_area_set_content` 不变，仍然不发。
11. **别的函数照常**：`lnv_scroll_area_state`、`_scroll_to`、`_reveal`、`_follow_pointer` 仍以 DIP 为单位，内容里的一点在 `x * zoom_x`。`_reveal_row` 不适用。任何一个新的命令都结束正在进行的缩放。
12. 第一次布局之前调 `zoom_to`、`zoom_to_show`，记着，布局好了再做，和 `_scroll_to` 一样；`zoom_by` 那时改的是开始时的倍数。没有人说过时倍数是 1，夹在范围里。**说过内容变了、还没有重新排版时也这样**（`lnv_node_invalidate_layout` 以后）：换一份文档，说一声，再“看全部”，看到的是新的那份，不是按旧内容算的地方；要求平滑的照样平滑（移植盲测的节点图时查出来的）。之后又滚动或缩放过，就不做了。
    `zoom_to`、`zoom_to_show` 按**到那里时**的滚动条算有多少地方：占位置的滚动条因为这次缩放才出现或消失时，照那时的再算一次，只多算一次。
13. **精度**：`x * zoom` 在 1e13 以内准到像素。(1e9, −2e9) 放大 64 倍是 1.3e11，还差两个数量级。
14. 错误：不是以 `ScrollArea` 为基类、数不是有限的或绝对值超过 1e30、倍数小于 1e-30、`min_zoom` 大于 `max_zoom`、`flags` 里有不认识的位，返回 `LNV_ERR_INVALID_ARGUMENT`，什么也不改。没有用 `set_zoom_content` 的节点问 `zoom_state`，倍数是 1、`x` 和 `y` 是滚动位置，也能画。能在哪里调用和 `_set_content`、`_state`、`_scroll_to` 一样（§3.3）。
15. **键盘**：缩放的快捷键不做进核心，指南给一段能照抄的（Ctrl +、−、0，看全部，看选中的），这样用键盘和读屏软件的人也能缩放。
16. **`STICK_FIT` 到什么时候为止**：有人缩放或滚动；或者有指针被捕获着、内容的大小变了，否则把一块往外拖时整个内容会从指针下面缩走。`zoom_to_show` 不说显示哪一块时（全是 `NAN`）又重新开始。拖完一个节点整个画面会跟着变，所以编辑器不写它，打开时调一次 `zoom_to_show`；图片查看器写。
17. 只缩放横向时，`zoom_to_show` 在纵向只滚到露出来为止，`NAN` 不动。`ENDS_NONE` 的方向，`LnvScrollState` 的 `min`、`max` 是正负无穷。

**只在用到时进程序**：和拖放一样（`ui->drag`），第一次 `set_zoom_content` 时建一个带函数表的对象挂在 `LnvUi` 上，核心里只留几处“有没有”的判断。

**和任务书不同的一处**：任务书要“一个函数处理所有手势”，由控件在 `event` 里调。这里改成写在 `flags` 里。理由：按着空格的左键必须在控件之前拿走，否则每个控件都要记得先问“现在是不是在平移”，漏了就会一边平移一边框选；中键拖动时的捕获、Esc、失去焦点也都不用控件配合。

### 18.2 光标马上换（`KI-2203`）

不加函数。现在光标在控件收到 `POINTER_MOVE` **之前**定（`ui_events.c:906`、`:941`），所以晚一次移动；按着键时那一段代码不走，所以完全不变。改成：

- **什么时候定**：每次 `lnv_ui_update` 的最后，只此一处。事件本来就只在它里面派发，所以每个指针事件之后也都是对的；鼠标不动时改 `cursor` 也生效，内容在鼠标下面滚过去也对。
- **按谁的**：有节点捕获着指针（按着键）时，从那个节点开始往上找，外面的控件自己的部分（分隔条）这时不算；否则从指针下面的节点。滚动条上是箭头，拖着滑块时也是。拖放进行中仍归拖放（`ui_drag.c:625`）。
- 每次都比较，没有变就不调用 `set_cursor`，和现在一样。
- **指针停着时，它下面是谁只在有东西可能动过时才重新找**：排过版、换过样式，改了 `transform`、`transformOrigin`、`clip`、`zIndex`、`hitTestVisible`，关了弹出层（指针在弹出层上时，关掉以后它下面暂时没有节点，也要找），滚动条来了或走了，带 `hit_test` 的控件说过要重画。找一次要看过所有的节点，一万个节点时 0.25～0.5 毫秒（Windows Release，2026-12-27，Core i7-14650HX），别处有动画时不该每帧都付。
- 现有的程序会看到：按着键拖动时，光标停在被拖的那个控件的样子上，不会随着经过别的控件变。内置控件逐个量过（`ui.cursor.built_in`），以前没有的一起补上：`TextArea`、能选中的 `RichText` 是文字光标，`RichText` 的链接是手，`TableView` 的列边、`DockSpace` 的分隔条、`PropertyGrid` 两列之间的线是左右（上下）箭头。

加两个形状，`.lnvl` 里写 `grab`、`grabbing`：

```c
#define LNV_CURSOR_GRAB 13u      /* an open hand: this can be moved around */
#define LNV_CURSOR_GRABBING 14u  /* a closed one: it is being moved */
#define LNV_CURSOR_COUNT 15u
```

| 平台 | `GRAB` | `GRABBING` |
|---|---|---|
| macOS | 系统的 `openHandCursor` | 系统的 `closedHandCursor` |
| Windows、Linux | 指着的手（和 `POINTER` 一样） | 四个方向的箭头（和 `MOVE` 一样） |
| Android、iOS | 现在什么光标都不能设，不变 | 同左 |
| 应用自己的窗口（`LnvPlatformHostServices`） | 原样给它 13 | 14 |

Windows 没有这两个系统光标；Linux 的主题里有，但 SDL 没有给出取它们的办法。要一样就得自己带两张图，这次不做。

### 18.3 用代码选中 `TextField` 的文字

照 `lnv_text_area_*` 的样子，放在 `ui_pro.h` 里它们旁边。位置是 `text` 属性里的字节，也对着密码框：

```c
LNV_API LnvResult lnv_text_field_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range);
/* start_byte is where the selection begins, end_byte the caret; UINT32_MAX: the end of the text, so {0, UINT32_MAX} is all of it. */
LNV_API LnvResult lnv_text_field_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range);
```

`UINT32_MAX` 对 `lnv_text_area_set_selection` 也开始有效（以前返回 `LNV_ERR_INVALID_ARGUMENT`）。先选后给焦点、先给焦点后选都行，结果一样。返回值照 `TextArea`：不在字符边界上、超出文字、不是 `TextField`，是 `LNV_ERR_INVALID_ARGUMENT`。

### 18.4 启用以后马上能得到焦点

现在 `lnv_node_focus` 看的是上一次 `lnv_ui_update` 算好的样子，所以刚把 `enabled` 设回真、`visibility` 设回可见，要等一帧。改成看属性**现在**的值，从这个节点一直看到窗口的根。反过来也一样：刚停用的，马上给焦点会失败。头文件写明什么情况返回 `LNV_ERR_PRECONDITION`。命令不可用、样式规则改了 `enabled` 引起的停用，仍以上一帧为准。

### 18.5 事件的路由写在旁边

`ui.h` 里每个 `LNV_UI_EVENT_*` 后面写上它怎么走，例如：

```c
#define LNV_UI_EVENT_KEY_DOWN 8u    /* preview, bubbles */
#define LNV_UI_EVENT_FOCUS_LOST 13u /* only the node itself */
#define LNV_UI_EVENT_CLICK 14u      /* bubbles; args: const LnvClickEventArgs * */
```

对得上靠两道检查：`check_repo.py` 拿注释和登记表（`ui_registry.c`、`metadata/widgets/*.json`）逐个比，缺一个、错一个都失败；调试构建里派发时断言用的路由和登记的一致。这样注释、登记、实际三样是一回事。

### 18.6 在 `arrange` 里想告诉应用一件事

现有的定时器就能用，不加函数：`lnv_widget_set_timer(self, 自己的编号, lnv_ui_time_ns(self->ui))` 在 `arrange` 里能调，下一帧一开始就来 `LNV_UI_EVENT_TIMER`，在那里发事件；节点没有了它也跟着没有。`lnv_ui_post` 不合适：它只带一个指针，控件可能在那之前被销毁，状态也会挪动。写进指南。缩放这件最常见的事，§18.1 第 10 条已经不需要它。

### 18.7 现在是不是高对比度

现在问不到。加一个主题令牌 `theme.highContrast`（`Bool`），三套内置主题都有，应用自己的高对比度主题也能写：

```c
LnvValue v;
const bool loud = lnv_node_theme_token(self->ui, self->node, "theme.highContrast", &v) == LNV_OK && v.type == LNV_VALUE_BOOL && v.u.b;
```

用令牌而不用函数：不加接口，子树用别的主题时也对，主题换了控件本来就会重画。

### 18.8 测试宿主

```c
Host *host_open_gpu(uint32_t width, uint32_t height, float scale, LnvBuiltinTheme theme); /* the graphics card, for measuring time */
void host_button(Host *h, LnvPointerButton button, bool down, float x, float y, uint32_t clicks, LnvKeyMods mods); /* any button */
void host_mouse_move_with(Host *h, float x, float y, LnvKeyMods mods); /* host_mouse_move while Shift or something else is held */
void host_key_down(Host *h, LnvKey key, LnvKeyMods mods);         /* again while it is held: the keyboard repeats it */
void host_key_up(Host *h, LnvKey key, LnvKeyMods mods);
void host_pinch(Host *h, LnvGesturePhase phase, float x, float y, float scale); /* on a touchpad; `scale` since the last one */
```

触控板两指平移已经有了（`host_touchpad`）。原来的函数不变。

### 18.9 指南

(c) 表里的每一条；7.9 的缩放例子换成 §18.1；7.15 的节点图补上画连线、拉线、框选、拖节点的骨架；加一个时间轴的骨架：刻度间隔随倍数选、左边和上面固定的部分、播放头。加一张代价表：圆角矩形、线、曲线、一行字、新字形、渐变、半透明的层，各要多少毫秒、多少内存、上限是多少，真显卡和软件设备各量一遍，写明机器和日期。

### 18.10 第 17 节留下的三条

- 例子 `LogView` 的 `read_line` 漏了 U+001C～U+001E。
- `lnv_scroll_area_reveal_row` 的头文件说“whatever `at_*` say”，补上：只在等着的行露出来的那一次。
- 行数接近 2^53 时，看得见的行偶尔多报一行：用大数减大数算的，改成只用离第一行的距离算。

### 18.11 这次不做

- **控件的画面缓存**（没有变的控件不重画）：另外设计。它和裁剪、半透明、像素比、显存上限都有关系，不是加一个标志能说清的。
- 读屏的“连线”角色。
- Windows 和 Linux 上真正的抓手图案（§18.2）。
- 旋转内容。两指转动的事件（`LNV_UI_EVENT_ROTATE`）照旧送给控件。

### 18.12 体积和测试

| 部分 | 谁会带上 | 预算 |
|---|---|---|
| 核心里的判断、光标、焦点、令牌 | 每个有界面的程序 | 3.5 KB（实测 3.0～3.3） |
| 边缘的种类、滚动条和读屏的百分比 | 基于 `ScrollArea` 的程序，不缩放也带 | 连上一行共 5.5 KB（实测 5.3） |
| §18.1 其余部分 | 调用了 `lnv_scroll_area_set_zoom_content` 的程序 | 再加 24 KB（实测 24.0） |
| §18.3 | 只在被调用时 | — |

实测是 Windows Release，和 `main` 的 `23f76e00f` 比各节大小之和。前两行原来定的是 3 KB 和 5 KB，后来加上“指针停着时不重新找它下面是谁”（§18.2），多了约 0.3 KB。独立审查以后又多了 0.3 KB（弹出层关掉以后找光标、`RichText` 只问指针那里的链接、`KI-2204`）和 1.6 KB（只在缩放的程序里：先问拖动、里面的列表滚到头、滚动条变了再算一次、两指的收尾）。**批准时估的是 0.5 KB 和 6 KB，差得很远**，架构师看过代码后按实测改（2026-12-27）。差在哪里：
- 6 KB 是按“几个手势加一条动画”估的，没有数规则 7 的每一种收尾、第一次布局之前的命令、`STICK_FIT`、从不取整到取整的过渡、参数检查和错误文字。写出来是 1100 行、约 60 个函数、19 KB 代码，没有哪一块特别大。作比较：`widget_scroll_area.c` 是 23 KB，`ui_touch.c` 是 17 KB。
- 0.5 KB 漏算了三套主题各多一个令牌（约 0.5 KB）、每个能拖的内置控件的光标、启用后马上能得焦点的那一段。

链接检查（`check_drag_zero_link.py`）看着：不调用的程序里没有 `widget_zoom_area.c` 的任何函数。

- 平移缩放：和一个照定义写的模型（一个点、一个倍数，不看实现）用随机操作对照：滚轮、两指、各种拖动、三个命令、动画途中打断、换大小、换像素比、换内容；每一步比指针下面的点，差不超过半个像素，(1e9, −2e9) 附近也一样；滑块的长短在只平移时不变。
- 收不住的每一种（规则 7）各一条；控件在 `SCROLL` 里销毁自己；内存不够。
- 光标：三种情形（移动中、按着、静止）先写会失败的；全部内置控件拖动时的样子。
- 验收：盲测的 `node_graph.c` 改用这些接口，它自己的 115 项仍然全过；去掉绕光标、绕全选的办法；记下少了多少行，改了哪几项比较。

### 18.13 已定（架构师，2026-12-27）

1. **手势写在 `flags` 里**，不用在 `event` 里调函数（§18.1 末尾）。
2. **`HARD`、`CENTER` 的边缘仍然夹住**，`FREE`、`NONE` 不夹（规则 2）。
3. **`LNV_CURSOR_COUNT` 从 13 变 15**，改 ABI 基线（`docs/decisions/2026-12-27-cursor-count.md`）。
4. **`theme.highContrast` 做成令牌**（§18.7）。
5. **Windows、Linux 上抓手用最接近的**（§18.2），不带自己的图。
