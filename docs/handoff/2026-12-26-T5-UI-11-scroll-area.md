# 交接：T5-UI-11 第 1 部分 · `ScrollArea`，从有状态的控件派生（RFC-0043 §4、§5、§10.2）

- **日期**：2026-12-26
- **分支**：`claude/T5-UI-11-scroll-area`（从 `40a0bf188` 开，那是 PR #500 的最后一个提交）
- **状态**：implemented (untested on macOS、Android、iOS，以及真的触摸屏和触控板)，审查过
- **作者**：Claude

## 现在的样子

- **`ScrollArea`**：应用派生一个类，只说内容多大、自己画。滚轮、平滑滚动、滚动条、手指的滑行和回弹、拖放时在边上滚动、读屏，都和内置控件一样。接口在新头文件 `lunivect/ui_custom.h`。
- **派生不再崩溃**：接在 `ListView` 之类后面的类真的能滚动、换位置；没写清楚的在登记处得到错误，文字说明哪几个回调会拿错状态、能选哪些类。
- **类描述**：清零就是合理的默认；每种错误都有文字。
- **没有 `ScrollArea` 的程序**不带它的代码，链接映射检查里加了一项。

| 文件 | 内容 |
|---|---|
| `src/ui/widgets/widget_scroll_area.c` | 新文件：`ScrollArea` 全部，符号都以 `lnv_uiarea_` 开头 |
| `include/lunivect/ui_custom.h` | 新头文件：`LnvScrollContent`、`LnvScrollState` 和五个函数 |
| `src/ui/ui_registry.c` | 登记时的检查；派生类接在父类后面的规则（`lnv_uireg_extend_`）；取状态的函数 `lnv_ui_state_`（某一层的）、`lnv_ui_builtin_state_`（内置类的） |
| `src/ui/ui_tree.c`、`ui_events.c`、`ui_props.c` | 一层层地 `init`、`fini`、`event`、`property_changed` |
| `src/ui/ui_scroll.c`、七个会滚动的控件 | 一次滚多少改成 `double` |
| `tests/ui/test_ui_area.c`、`test_ui_custom.c`、`ui_derived.c` | 见“测试” |

## 需要知道的

- **接在后面时，两段状态在同一块内存里**，父类的在最前面，所以内置代码里直接转换 `n->widget_state` 的地方照样对。回调里的 `self->state` 是写这个回调的那个类的一段。
- **内置代码要问“是不是 `ListView`”时用 `lnv_ui_kind_`，不要比 `widget_id`**。要拿状态用 `lnv_ui_builtin_state_`。直接比编号的地方对派生类不起作用，`ui.derived` 会发现。
- **以后给内置控件补一个它从前没有的回调时**，填满了回调的老派生类会变成“没填满”。这种回调只让写了标志的类继承，不参加登记时的检查。`ui_registry.c` 里有注释。
- **`ScrollArea` 的位置是 `double`，画的时候只把差值转成 `float`**。应用也要这样做：先减 `x`、`y`，再转 `float`。先转再减，从八百多万 DIP 起就会差半个 DIP（`float` 在那里只能表示整数）。
- **`lnv_scroll_area_set_content` 不发 `onScroll`**，也不打断正在进行的动作。
- **`default_rules` 还没有做**：给了就返回 `LNV_ERR_NOT_IMPLEMENTED`（第 2 部分）。
- **接着内置控件的类也能收到捏合**：它的 `event` 收到 `LNV_UI_EVENT_PINCH`、`LNV_UI_EVENT_ROTATE`，返回 `true` 就归它，和别的自定义类一样。除此之外手指照那个内置控件的规矩：先等，再滚动。
- **每个类记下了自己登记的事件**（`own_events`），第 3 部分读写 schema 时要用，现在没有人读，只有测试 `ui.custom.own_events`。

## 和 RFC 不同的地方

都写进了 RFC 开头的“PR 1 实现时定”和对应的小节：

- 写了 `LNV_WIDGET_CLASS_EXTENDS_BASE` 就一律接续；父类是 `ScrollArea` 的，以及没有任何代码的子类，不写也接续。
- 多开放 `Button`、`Slider`、`Text`。
- `touch_drag` 对每个自定义类都有效。
- 滚轮和手指一次走的量仍是 `float`。
- 正往末尾去的动作，内容变长时离末尾的距离不变。

另外，`lnv_menu_open`、`lnv_dialog_open` 仍然能打开填满回调的老派生类，只是不再碰它的状态（RFC §5.3 原来说返回错误，那会让原来能用的程序不能用）。

## 体积

x64、MSVC 发布版、静态链接（起点 `40a0bf188`）：

| | 字节 |
|---|---|
| `hello-ui.exe`（没有 `ScrollArea`） | 4 965 376 → 4 967 936，**+2 560**；上限 2.8 KB |
| 其中登记和派生 | +512 |
| `ScrollArea` 自己（只有注册了它的程序才带） | **15 608**，RFC §13 估的是 3.5 KB |

`hello-ui` 多出来的 2 560 字节分在：`ui_events.c` +736（滚轮改成可以从 `ScrollArea` 里问，事件交给父类和子类两层）、`ui_semantics.c` +532（按层取状态、滚动百分比）、`ui_layout.c` +504（滚到可见、输入法避让认识 `ScrollArea`）、`builtin_themes.c` +464（三套主题各一条 `ScrollArea` 规则）、`ui_tree.c` +384（一层层 `init`、`fini`）、`ui_props.c` +284、`ui_touch.c` +232、`ui_scroll.c` +204；`ui_registry.c` −736、`widget_menu.c` −380。每个目标文件的数是从链接映射里减出来的，合计和文件大小差在对齐上。

`ScrollArea` 比估计大，原因写在 RFC §13。

## 测试

| 用例 | 内容 |
|---|---|
| `ui.area.*`（35 条） | 和同样内容的 `ListView` 逐帧对照滚轮、触控板、滑块、翻页、手指、滑行、回弹（各 6 种配置）；1e12 和 1e13 DIP 高时开头、中间、末尾逐像素；负的起点和起点改变；粘在末尾；classic 滚动条占位置；第一次排列之前；RFC §3.3 的时机表逐格；在事件、`TIMER` 里销毁自己和父节点；读屏；嵌在 `ScrollView` 里和反过来；每一次分配失败；随机的 `ui.area.anything` |
| `ui.custom.*`（19 条） | §5.3 的表逐行；三层派生，每一层 `init` 失败，在每个回调里销毁自己和父节点；每个有状态的内置类各试一次；18 个回调各自拿到自己那个类的状态；旧大小的结构；清零的属性；每种错误的文字；每一次分配失败，失败后什么也不留下 |
| CTest `ui.derived`（282 条） | 用派生类代替内置控件，把滚动、触摸、换位置、标签页和基本控件的测试再跑一遍 |
| `golden.*.ui_scroll_area_{light,dark,contrast}` | 三套主题各一张：冻结的表头、classic 和 overlay 滚动条、`contentInsets`、1e12 DIP 高的内容 |
| `check_drag_zero_link.py` | 没有用 `ScrollArea` 的程序里不能有它的代码，用了的必须有 |

跑过的（本机，2026-12-26）：

| 配置 | 结果 |
|---|---|
| Windows Debug（静态）、Windows Release（动态库） | 各：`ui.` 1164、`ui.derived` 282、`layout.` 128、`platform.host.` 43、`golden.d3d11.ui_` 和 `golden.d3d12.ui_` 各 66，0 失败 |
| Linux Clang，ASan+UBSan+LSan | `ui.` 1164、`ui.derived` 282、`layout.` 128、`platform.host.` 46、`golden.vulkan.ui_`（lavapipe）和 `golden.gles3.ui_`（llvmpipe）各 66，0 失败；`ui.area.anything` 另跑 6000 轮，每轮 400 步，没有失败 |
| Linux GCC 发布配置，完整编译 | `ui.` 1164、`layout.` 128、`platform.host.` 46、`golden.vulkan.ui_` 和 `golden.gles3.ui_` 各 66，0 失败 |
| 单文件版（GCC、Clang） | Clang（C 和 C++，小的和完整的两份）、GCC（完整的）都编得过 |
| 七个会滚动的内置控件和起点提交逐帧比较（随机输入，每轮 300 步，ASan+UBSan） | 鼠标 1200 轮、手指 900 轮、拖放 900 轮，0 轮不同。用接着内置控件的类代替时：鼠标 1200 轮 0 不同；手指 900 轮里 10 轮、拖放 900 轮里 15 轮不同，只因为这种类现在也能收到捏合（KI-2151），临时关掉这一条后 1800 轮 0 不同 |

**故意改坏**：
- 从改过的库代码里随机取 160 处：11 处编不过，24 处测试没发现；补用例后其中 8 处能发现。
- `widget_scroll_area.c` 能改的 433 处全部改一遍：10 处编不过，70 处测试没发现；补用例后其中 34 处能发现。
- 剩下的逐个看过：改完结果一样的（例如容差从 0.01 像素变成 0.02），或者本来就走不到的防护。

ASan 在登记代码里查出一处真的错误并修了：没有写范围的属性，它补全后的描述在读之前已经出了作用域。

## 独立审查

没有参与编写的子代理审查了 `24790e4c3`，没有必须改的。照建议改了：

- 父类的 `init` 里设属性时，子类的 `property_changed`、`event` 不再在它自己的 `init` 之前被叫到（那时它的状态还全是 0）。
- 父类不能接续时（例如 `CheckBox`），错误文字直接说把它放进控件里面，不再先让人写标志。
- `ui_custom.h` 写明子节点只在 `view` 里看得见、点得到。
- 内容的数字最大 1e30，再大返回错误：约 1e33 时动作不一定停得下来。
- 登记 KI-2152（应用的类先登记、又有和内置属性同名的属性），以前就有，没有改。

审查时另外做的：46 个填满回调的老派生类各调 94 个公共函数；三层派生在各回调里乱来 3.2 万轮；内置控件和 `main` 逐行比较 760 轮，2266 张图的像素相同；自己写了一个十万行的列表，滚轮、滑块、手指、键盘、拖选、读屏各走一遍并看了离屏图。没有发现别的问题。

改完并入 `main`（PR #502）以后重跑过：Windows Debug 上整组 `ui.` 1170 条、派生类 385 条、布局 102 条，0 个失败；单文件版（Clang，C 和 C++）编得过。Linux、发布配置和参考图没有在改完以后重跑，由 PR 的 CI 跑。

## 还没有做、没有测

- **Metal 的 3 张参考图**（`tests/golden/ref/metal/ui_scroll_area_*.png`）要从 macOS CI 取；在那之前 `golden.metal.ui_scroll_area_*` 会失败。
- 没有在 macOS、Android、iOS 上测试；没有用真的触摸屏、触控板和读屏软件试过。
- `default_rules`、文字和主题的函数、通知读屏软件：第 2 部分。
