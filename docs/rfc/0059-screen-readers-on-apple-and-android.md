# RFC-0059：iOS、macOS、Android 的读屏

- 状态：Accepted（2026-12-30；A、B、C 三步 2026-12-31 做完，D、E 两步 2027-01-01 做完。审查的决定已经写进各节，§10 是问题和答案）
- 任务：`T7-A11Y-01`
- 模块：`Lunivect::App`（`src/app/a11y_*`），两个 Apple 后端和 Android 后端各多一个内部入口。没有新的公共函数；多一个属性 `accessibleHeading`（§2.6）和几条内置文案（§5.3）
- 依赖：`RFC-0017`（语义树、事件、动作）、`RFC-0023` §4（文字的单位、密码）、`RFC-0025` §3.1.3（Android 的不可变快照）、§11（三个系统的对照表）、`RFC-0043` §8（自己写的控件）
- 和 `RFC-0025` §11 的关系：那里定了用哪一套系统接口、放在哪个文件；这里定共用什么、怎么合并、怎么稳定、怎么测。冲突时以这里为准（§9 列了改动）

## 1. 现在有什么

`LnvUi` 已经有完整的语义树：`lnv_ui_semantic_root`、`_children_ex`、`_info`、`_parent`、`_hit_test`、`_action_ex`，加一个观察者，每次 `lnv_ui_update` 结束时把变化一起交出来。Windows 的桥（`a11y_win32.cpp`，2913 行）只用这些函数。所以三个新桥不需要新的数据，缺的是“从一棵界面树，到一个人一项一项听下去的东西”这一步。Windows 上这一步由读屏软件自己做（NVDA、讲述人会合并、会跳过），VoiceOver 和 TalkBack 不做，给什么念什么。

## 2. 共用的一份：`src/app/a11y_tree.{h,c}`

纯 C，不碰系统，桌面上测。三个系统都用。**Windows 和 Linux 的成品里没有它**：`src/app/CMakeLists.txt` 在桌面上不把它编进库，只有测试程序和基准编它（macOS 的库有）；CTest `app.unused_reader`（`tools/checks/check_unused_parts.py`）守着。Windows 的桥只用旁边很小的 `a11y_name.c`。

### 2.1 一个节点念什么

```c
typedef struct LnvA11yNode_ {
    LnvSemanticId id;
    LnvSemanticRole role;
    const char *name, *value, *hint;   /* UTF-8 in the buffer of the reader; "" = nothing. Never the text of a password */
    uint32_t states, actions;          /* LNV_SEM_STATE_*, LNV_SEM_ACTION_* */
    LnvSemanticFlags flags;
    LnvRect bounds;                    /* DIP in the window */
    uint32_t level;                    /* of a heading, 1 to 6, or how deep in a tree (a TREE_ITEM); 0 = neither */
    uint32_t place, places;            /* pos_in_set, set_size */
} LnvA11yNode_;

LnvResult lnv_a11y_read_(const LnvUi *ui, LnvSemanticId id, LnvStrBuf *text, LnvA11yNode_ *out);
```

- **名字**：应用写的（`accessibleName`、`text`、`title`）；没有就用 `labelled_by` 指的那个节点的；还没有，控件用**里面的文字和图片的名字**，按画面上的次序用“, ”连起来，最多 512 字节；里面另外停的控件不算（一行里有个“删除”按钮，行的名字里没有“删除”）。没有名字的输入框用占位文字，这一条在 `lnv_ui_semantics` 里，四个系统都有。拼名字的函数单独一个文件 `src/app/a11y_name.c`，Windows 的桥也用（§6）。
- **值**：`value_text`；没有就用数字，有上下限的念百分比。密码只给圆点，个数和控件显示的一样多。
- **提示**：`description`。

### 2.2 在哪里停：合并和跳过

1. 控件（按钮、复选、单选、开关、滑杆、进度、输入框、链接、菜单项、标签、下拉、微调、表头、单元格、列表行、表格行、树的行）**停**。提示条（`TOOLTIP`）、分隔线（`SEPARATOR`）不停。**表格**：内置的 `TableView` 给的是 `TABLE_ROW`，行停，名字是各格里的文字（控件自己拼，四个系统一样；格子里的控件照样另外停，文字不再念第二遍）；应用自己给了 `TABLE_CELL` 时格停，行只装它们。
2. 文字、图片：有名字就停；没有名字的图片是装饰，跳过。画布、图表：有名字就停。
3. 其余（分组、窗口、列表、滚动区、面板、工具栏）不停，只装别的；它的名字是这一组的名字。有名字又没有东西可停的，它自己停。
4. **控件里面的文字和图片不另外停。** 名字是从它们拼出来的，念两遍没有意思；名字是应用写的，就是应用说了念什么。控件里面的控件（一行里的“删除”按钮）另外停，排在它后面。这一条只对第 1 条列出的**角色**有效：`LNV_ROLE_GENERIC` 永远不吞里面的东西，它自己停不停看 §5.2。
5. 对话框、菜单开着时只有它里面的（`LNV_SEM_FLAG_IS_MODAL`）；`accessibleHidden` 照语义树已有的规则。

次序就是语义树的次序，也就是布局文件里写的次序。`RTL` 不用管：次序是逻辑上的。

### 2.3 编号

```c
uint32_t lnv_a11y_number_(LnvA11yIds_ *t, LnvSemanticId id);      /* 1 .. 0x7FFFFFFF; 0 = out of memory */
LnvSemanticId lnv_a11y_id_(const LnvA11yIds_ *t, uint32_t number); /* {0} = nobody has it any more */
void **lnv_a11y_object_(LnvA11yIds_ *t, uint32_t number);          /* what the bridge keeps with it */
```

20 位是格子，11 位是第几次用这个格子。节点在，编号就不变；`NODE_DESTROYED` 时格子空出来，次数加一，所以旧编号不会指到新的节点。空格子先进先出地用；一个格子用满 2047 次就不再用它，次数不转回来。

`ListView` 会把滚出去的节点拿来当另一行：同一次更新里先有 `NODE_DESTROYED`，后面同一个 `LnvSemanticId` 又活着。所以**处理完整批事件以后才给新编号**，旧对象从此查不到，不会接着指向换了内容的节点。Android 要的正是 31 位的整数；两个 Apple 桥把自己的对象挂在格子上，**同一个节点一直是同一个对象**，否则 VoiceOver 的光标每次更新都跳回开头。超过一百万个就不再给编号，记一条日志。

### 2.4 没有滚出来的行

`ListView`、`TableView`、`TreeView` 和用 `semantic_row` 的控件只有看得见的行。不新造行，靠滚动：

```c
void lnv_a11y_reached_(LnvUi *ui, LnvSemanticId id);   /* the reader's cursor has come to it */
```

（实现时它要记光标，所以第一个参数是整棵树：`lnv_a11y_reached_(LnvA11yTree_ *t, uint32_t number)`。）三指翻页（iOS）也在共用的一份里：`lnv_a11y_scroll_` 滚过看得见的九成，回答“第 3 页，共 10 页”。

光标到了一行：它没有全露出来，就 `SCROLL_INTO_VIEW`；它是列表里最前或最后一行看得见的，而 `place` 说前后还有，就把列表滚一页，留下这一行。下一次更新以后，它后面就有新的行，再划一下就到。`place`、`places` 照样报，所以念的是“第 57 项，共 1000 项”。TalkBack 自己会在到头时发滚动动作，macOS 有整页滚动，它们只用到前一半。

### 2.5 事件变成通知

观察者里只记下来，**等 `lnv_ui_update` 返回以后再发**：发通知时系统会当场回来问，而那时还在更新里面。一次更新最多：

| 这一次里有 | 发什么 |
|---|---|
| 对话框、菜单、新的整页来了或走了 | 换屏一次，光标去它的第一项（走了就回到原来那一项） |
| 光标所在的节点没了 | 布局变了一次，带着接替它的那一个（下面） |
| 开始、结束编辑，或者程序自己换到下一个框（iOS，§3） | 布局变了一次，带着换上来的对象；和同一次更新里别的消息合成一条，不念两遍（`lnv_a11y_news_edited_`） |
| 其他结构变化 | 布局变了一次，不移动光标 |
| 键盘焦点动了 | 光标跟过去 |
| 值、状态、名字变了 | 见下表 |
| `lnv_ui_semantic_announce`、`accessibleLiveRegion` | 念出来；`POLITE` 排队，`ASSERTIVE` 打断 |

**光标所在的节点没了，谁接替**：同一个列表里同一个 `pos_in_set` 的那一行；没有就是次序上它后面的那一个，再没有就是前面的。不管它的话，系统多半跳到第一项。在它上面插入一行时编号不变，光标不动。

**名字从里面的文字来的**（按钮里放一个 `Text`、列表的一行），文字变了事件只说那个 `Text` 变了，按钮自己没有事件。所以树记着光标处那个名字的哈希，每次有文字变了就再算一次，不一样才说“名字变了”；光标不在的地方下次被问到时现读，不用通知。同一条路上还有一件事：从没有名字变成有名字、或者反过来的节点，要不要停会变，那时才重新找一遍停的地方；时钟、计数这样一直有名字的，变一百次也不重找。

**下拉框打开以后**，每一项由下拉框自己报（弹出的列表不再报一遍，`KI-2267`），有位置、有“第几项，共几项”，次序上排在框的后面；光标在某一项上而它关上了，光标回到框。

值、状态、名字变了，三个系统不一样：

| 系统 | 做什么 |
|---|---|
| iOS | **不发**：没有“值变了”这种通知，拿“布局变了”顶替会把整个元素重念一遍并且响一声。滑杆加减、开关激活以后 VoiceOver 自己重念；进度条带 `UIAccessibilityTraitUpdatesFrequently` |
| macOS | 系统不说它的光标在哪，所以凡是它拿到过的元素变了都发：`NSAccessibilityValueChangedNotification`（名字是 `TitleChanged`，选区是 `SelectedTextChanged`，树的展开收起是 `RowExpanded`、`RowCollapsed`）；一次更新最多 16 条，满了以后有键盘焦点的和光标上次所在的那个会挤掉别的（`lnv_a11y_note_`），进度条一秒最多一次 |
| Android | `TYPE_WINDOW_CONTENT_CHANGED` 带上变的是什么，进度条一秒最多一次 |

### 2.6 标题

新属性 `accessibleHeading`（0–6，默认 0 = 不是标题），写进 `LnvSemanticInfo.level`。哪种节点都能写：点开一段内容的小标题既是按钮又是标题。不从样式名猜，免得大字都成了标题。四个系统都接：iOS 的 `UIAccessibilityTraitHeader`、macOS 的 `AXHeading` 加层级、Android 的 `setHeading`、Windows 的 `UIA_HeadingLevelPropertyId`。

## 3. 三个系统各自的

| | iOS | macOS | Android |
|---|---|---|---|
| 对象 | `UIAccessibilityElement` 的子类，由窗口的视图交出 | `NSAccessibilityElement` 的子类 | `AccessibilityNodeProvider`，Java 一个类，读 C 的快照 |
| 层次 | 几乎是平的：一串停的地方；列表、表格、对话框、滚动区是容器 | 一样是平的，列表、表格、树多一层（`AXList`、`AXOutline`） | 和 iOS 一样：停的地方，加上列表、滚动区、标签栏、对话框这几种容器，别的不交出去 |
| 线程 | 主线程，就是界面线程，问的时候现读 | 同左 | 问在 Java 主线程，界面在 Lunivect 线程，所以用快照 |
| 动作 | 激活、加减、三指滚动、两指搓（返回）、自定义动作（上移、下移；iOS 18 以前还有展开、收起） | 按下、加减、滚到看得见、`accessibilityDisclosed` / `accessibilityExpanded` | `performAction`，查快照后立刻回答，真正做在 `lnv_ui_post` 里 |
| 开始 | 有人第一次来问 `accessibilityElements` | 有人第一次来问孩子 | `AccessibilityManager` 说有服务开着 |

**生命周期。** 窗口拥有桥，桥拥有对象和编号表。节点没了，对象还可能在系统手里：它的 `ui` 清空，以后问什么都答“没有”，不碰已经释放的内存。窗口销毁时全部这样处理。对象里存着上一次读到的内容，在布局或绘制中间被问到时就答那一份。

**iOS 的几样。** `accessibilityElements` 的结果留着，结构变了才重做：系统会连着问很多次。两指搓走和安卓返回键、`Esc` 同一条路，没有东西可关就答“没处理”。不是模态的浮层（提示、下拉、贴着的工具条）盖住控件时，手指摸到的必须是上面那个。能自己回答的办法（`accessibilityHitTest:withEvent:`）iOS 18 才公开，那里用 `lnv_a11y_at_` 答。以前的系统按外框自己挑，iOS 15 挑最小的，16、17 挑最左上的（[Flutter 的 `SemanticsObject.mm`](https://github.com/flutter/flutter/blob/master/engine/src/flutter/shell/platform/darwin/ios/framework/Source/SemanticsObject.mm) 里写着，它为此改写了一个私有方法；我们不用私有方法），所以那三个版本上手指在非模态的浮层上可能摸到下面的控件，一项一项地划不受影响。

“第几项，共几项”接在值的后面念（iOS 没有这两个字段）。复选和开关 iOS 17 起带 `UIAccessibilityTraitToggleButton`，值给 `"1"`、`"0"`，由系统翻成“开”“关”；以前的系统用“已选中”。

**iOS 的输入框。** 正在编辑的那一个，交出去的是第 3 批那个实现了 `UITextInput` 的视图，`accessibilityFrame` 是控件的（视图本身不挪）：逐字念、念删掉的字、用转子移动光标，系统只对实现了 `UITextInput` 的对象做。没有在编辑的是普通元素，激活就是给它焦点。开始编辑时元素换了对象，要发“布局变了”带上那个视图，结束时反过来，否则光标丢了。

**macOS 的视图是 SDL 的。** 不改 SDL：用 `class_addMethod` 给它的视图类补上 `accessibilityChildren`、`accessibilityHitTest:`、`accessibilityFocusedUIElement` 三个方法，查不到桥就走 `super`。这改的是整个进程里那个类，嵌在别人程序里时别人的窗口也用它，所以 `class_addMethod` 返回 `NO`（那个类自己已经有这个方法）时不覆盖，退到透明子视图（不接鼠标）。类就是 `NSView` 本身时也用子视图。另外给窗口的类补上 `accessibilityFocusedUIElement`：打字时 SDL 把键盘焦点交给它自己的一个小视图，系统问“焦点在哪”时只问那一个，就问不到我们（[AccessKit 为 SDL 也做了这一件事](https://docs.rs/accesskit_macos)）。窗口的类就是 `NSWindow`、`NSPanel` 时不动。

**macOS 的几样。** 一个类代表所有的元素，由 `isAccessibilitySelectorAllowed:` 说这一个有哪些，否则一行文字也会报最小值。单独的文字把内容当“值”报，没有“标签”，和 AppKit 自己的一样。输入框的字、行、选区可以读，偏移换成 UTF-16；密码框不给这一组。表格当成列表念，一行一个，不报行列（`RFC-0025` §11 里写过“表格”角色，没有做）；表头是单独的几项，排在行的前面（`KI-2265`）。拖出去的独立停靠窗口和主窗口共用一个界面，还没有自己的桥。

**Android 的快照。** 系统在 Java 主线程上问，界面在另一个线程，所以每次更新以后把要答的都写进一整块连续的内存（`a11y_shot.c`：表头、节点、文字，全是 32 位的偏移），交给 Java 的 `LnvAccessibility`，以后没有人再改它。和写设计时不同的几处：

- **没有引用计数。** 这一块是 Java 的一个 `byte[]`：主线程手里只有最后那一块，旧的由 Java 回收。原来写的锁和计数都不需要。
- **只交停的地方和几种容器**，不是照语义树嵌套再标“不重要”。在哪里停由 `a11y_tree.c` 定，三个系统一样；交出去的少，一块也小。
- 只有外框在变时（滚动、动画）一秒最多 10 块，停下来再给一块准的。
- 动作先在那一块里查有没有，马上答，真正的事排进一个队列，由界面在下一次更新里做（最多排 256 件，多出来的答“没做”）。
- **摸屏探索**自己做：手指的位置也排进队列，由界面答“上面是哪一个”，因为浮层盖着谁只有它知道。答案晚一帧左右到，再发 `TYPE_VIEW_HOVER_ENTER`、`_EXIT`。
- `ACTION_ACCESSIBILITY_FOCUS`、`ACTION_CLEAR_ACCESSIBILITY_FOCUS`、`findFocus`，和 `TYPE_VIEW_ACCESSIBILITY_FOCUSED`；输入框里按字、按词移动光标（`ACTION_NEXT_AT_MOVEMENT_GRANULARITY`）、选中、改字。
- 不继承视图：`setAccessibilityDelegate` 里给 `getAccessibilityNodeProvider`。
- 应用没有带这个 Java 类时（自己裁过 AAR 的），没有读屏，别的照常。


## 4. 没有开读屏时的开销

- **iOS、macOS：每次更新零。** 没有人问过，就没有观察者（`lnv_ui_update` 里已有的一个空指针判断），没有对象，没有内存；每个窗口只多一个指针。“有人问过”以后才开始，**一直留到窗口关掉**：语音控制和全键盘访问也读这棵树，可是没有办法知道它们开没开，画面静止时它们不来问。只有程序进后台或者收到内存警告，而且 VoiceOver 和切换控制都关着时，才全部放掉，下次有人问再建。
- **Android：每次更新零。** `AccessibilityManager` 说没有服务时不生成快照。有服务才开始；密码管理器也算一种服务，那时付快照的钱。
- 带 `LNV_PLATFORM_WINDOW_NO_A11Y` 的窗口，连那个指针也没有。
- **程序大小不是零**：每个用界面的苹果程序都带着。目标：共用部分 9.4 KB，iOS 12.6 KB，macOS 25.3 KB；Android 11.3 KB 加 Java 24.3 KB（压缩后 10.8 KB）。前三个是量到的数（A、B、C 步；本机 clang 按 arm64、`-Os` 编出的目标文件，不是成品里的差），原来写的是 6、8、8 KB（2026-12-31 架构师接受，只有用界面的苹果程序才付）；以后以这三个数为准，再涨超过一成要说明。没有大块可以压：macOS 的一个类要答五十几个方法，Obj-C 自带的类和方法信息就占 7.7 KB；共用部分多出来的是滚动、光标接替和“名字变了”这几条，写目标时没有算进去。

  Android 的两个数 2027-01-01 量到，原来写的是 9 KB 和 6 KB。C 是两个目标文件（NDK r30 的 clang，`-Os`）；Java 是把整个程序的类编成 dex，有和没有 `LnvAccessibility` 的差。Java 里代码只有 8 KB，其余是方法、字段和字符串的名字；原生代码按名字找它们，所以用 R8 的程序也去不掉。没有再压。共用部分在这个编译器下是 12.1 KB，Android 这一步以前也是 12.1 KB，没有涨。
- 开着的时候：一屏 200 个节点整个读一遍 0.53 毫秒（系统来问时才读，一屏一次）；这也是以后的目标，原来写的是 0.3 毫秒（同一天接受）；观察者开着、这一帧什么都没变时 0.2 微秒，时钟在走时 2 微秒，多了或少了一个控件时 0.35 毫秒。基准 `bench-ui-reader`，数字在 `docs/performance/01-budget.md` §6（Windows 上量的）。

## 5. 应用自己写的控件

### 5.1 什么都不用做的

用内置控件搭的、接着内置控件写的、用 `semantic_row` 的列表：已经在语义树里。照指南 7.11 为 Windows 写过 `semantics` 的，三个系统直接能念。**三个新桥不要求应用多写一行。**

### 5.2 会漏掉的

自己画的、能点的控件，没有写 `semantic_role`、`semantics`，也没有 `accessibleName`：它没有名字，今天是“透明”的，读屏的人不知道它在那里。改成（角色是 `GENERIC`，或者是画了底色的盒子，也就是 `GROUP`）：

- **能得到键盘焦点的**，没有名字也停。它自己画的零件（取色器的滑块、分隔条）已经在语义树里时不算：念零件就够了。
- **只是接了点击的**，**有自己的名字**，或者里面没有任何念得出来的东西时才停。整页的背景常常接着一个点击（收起焦点、关掉浮层），它不能变成一个叫“按钮”的停留点。没有名字的图片和分隔线不算念得出来的：一个只有图标的盒子就是一个按钮。

这样停下来的有“点一下”这个动作，念成“按钮”；后来才接上点击、或者退订了，树也跟着变。调试构建里记一条日志，写出类名和 `id`，每个类只记一次。Windows 也一样，所以这一条写在 `lnv_ui_semantic_children_ex` 里。同一个检查写成函数，画廊的每一页在桌面的 CI 上跑一遍，内置控件一个都不许有。

### 5.3 内置文案

系统自己会念“已选中”“按钮”，有现成动作的也用系统的（Android 的 `ACTION_EXPAND`、`ACTION_COLLAPSE`、`ACTION_SCROLL_*`，iOS 18 起的 `accessibilityExpandedStatus`，macOS 的 `accessibilityDisclosed`、`accessibilityExpanded`）。只有系统没有的词要我们给，加 4 条 `LNV_UI_STR_*`，和已有的一样能换成别的语言：“上移一位”“下移一位”“展开”“收起”。2027-01-01 又加 4 条：Android 没有“链接”“标签页”这两种角色，念 `LNV_UI_STR_LINK`、`LNV_UI_STR_TAB`；表头按它排着时念 `LNV_UI_STR_SORTED_UP`、`LNV_UI_STR_SORTED_DOWN`，四个系统都用。

## 6. Windows 的桥

不改成用这一份：它已经在用，读屏软件自己会合并，改了要重新请人听。借三样：标题的层级（§2.6）、没有名字的也露出来而且能按（§5.2）、按钮没有名字时用里面的文字（§2.1，`a11y_name.c`），最后一样因为今天 `{ Button; { Text; text = "保存"; }; }` 在 Windows 上也没有名字。

## 7. 怎么自动测

| 在哪里 | 查什么 |
|---|---|
| 桌面，每个 PR | §2 的每一条规则：合并、跳过、次序、对话框、编号不变和不重用（滚一页以后旧编号查不到、同一个节点的新编号不一样；格子用满）、光标所在的行删掉和在它上面插入一行、模型整个重设、滚到头、通知怎么合、密码不出现在任何一个字段里、分配失败。快照一边换一边读（TSan）。画廊每一页的检查（§5.2） |
| iOS 模拟器（`ios.yml`） | 在进程里像 VoiceOver 那样走一遍 `accessibilityElements`：名字、特征、外框、次序；激活、加减、滚动真的起作用；没有人问以前桥不存在；窗口没了以后旧对象仍能安全地问。模拟器里没有 VoiceOver，通知经过我们自己的一个函数指针，用例看它收到什么 |
| macOS CI | 同样的一遍，走 `NSAccessibility` 协议。先确认 SDL 的视图会被问到（§3） |
| Android 真机 | 检查程序自带一个 `Instrumentation`（`Reader.java`），用系统给测试的 `UiAutomation` 当那个服务，不改系统设置，不开 TalkBack：先看没有服务时一块快照都没有做，再把每一页走一遍，对名字、角色、状态、外框、能不能点，从系统那边点、调、滚、打字，看应用收到没有。没有用 `uiautomator dump`：它只能看不能点，也收不到事件。`tools/android/device_test.py --reader` |
| 人 | VoiceOver、TalkBack 各一张五分钟的单子：打开检查程序，闭着眼把一个开关打开、把滑杆调到一半、在列表里走到第 30 行、填一个框、关掉对话框。**听起来自然不自然，只有人能说** |

## 8. 分几步

| 步 | 内容 | 大小 |
|---|---|---|
| A | `a11y_tree` 和用例，§5.2 的检查，画廊补名字 | 约 700 行加 500 行用例 |
| B | iOS：桥、检查程序多一页“读屏”、模拟器里的用例 | 约 550 行 |
| C | macOS：先试验，再写桥和用例 | 约 500 行 |
| D | Android：快照、JNI、Java 类、真机用例；四个系统的表头 | 825 行加 Java 678 行 |
| E | 指南一节“让看不见的人也能用”，特性矩阵，两张给人听的单子 | 文档 |

A、B、C 连着做（没有真机也能做完）；D 在两台安卓上做。

## 9. 不做什么，和 `RFC-0025` §11 不一样的

- Linux 的 AT-SPI2 照旧留给 1.1。盲文点显器、转子里自定义的类别、`AXCustomContent`、整页的 `performAccessibilityAudit`（要 Xcode 工程）不做。
- 字里的朗读方式（拼读、停顿）不做。
- `RFC-0025` §11 写着 iOS 有“标题”特征，可是语义里没有办法说一段字是标题：§2.6 加上了。
- 那里写通知在事件来时发，这里改成更新以后合起来发（§2.5）。

## 10. 问过架构师的（2026-12-30 定）

1. **标题。** VoiceOver 和 TalkBack 的人靠标题跳着听，网页都有。建议加一个属性 `accessibleHeading`（0–6，默认 0），写进 `LnvSemanticInfo.level`；`Text` 用的样式名是标题样式时**不**自动算，免得大字都成了标题。不加的话，三个系统上都只能一项一项划。**答：加，四个系统都接（§2.6）。**
2. **§5.2 的规则也用到 Windows 吗。** 建议是：没有名字也让它露出来，比不知道它在那里好；它在 `lnv_ui_semantic_children_ex` 里改，四个系统一样。会让现有程序在 Windows 上多出几个只念“按钮”的节点。**答：用，条件改窄（§5.2）。**
3. **动作的名字用谁的语言。** 建议用 `LNV_UI_STR_*`：应用没有翻译时是英文，和右键菜单一样。另一条路是问系统要，三个系统都没有现成的词。**答：用，系统有现成动作的用系统的（§5.3）。**
