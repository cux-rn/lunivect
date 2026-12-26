# 交接：T5-UI-11 第 1 部分 · `ScrollArea`，从有状态的控件派生（RFC-0043 §4、§5、§10.2）

- **日期**：2026-12-26
- **分支**：`claude/T5-UI-11-scroll-area`（从 `40a0bf188` 开，那是 PR #500 的最后一个提交）
- **状态**：implemented (untested on macOS、Android、iOS，以及真的触摸屏和触控板)，等独立审查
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
| `src/ui/ui_registry.c` | 登记时的检查；派生类接在父类后面的规则（`lnv_uireg_extend_`） |
| `src/ui/ui_tree.c` | 取状态的几个函数：`lnv_ui_state_`（某一层的）、`lnv_ui_builtin_state_`（内置类的） |
| `src/ui/ui_scroll.c`、七个会滚动的控件 | 一次滚多少改成 `double` |
| `tests/ui/test_ui_area.c`、`test_ui_custom.c`、`ui_derived.c` | 见“测试” |

## 需要知道的

- **接在后面时，两段状态在同一块内存里**，父类的在最前面，所以内置代码里直接转换 `n->widget_state` 的地方照样对。回调里的 `self->state` 是写这个回调的那个类的一段。
- **内置代码要问“是不是 `ListView`”时用 `lnv_ui_kind_`，不要比 `widget_id`**。要拿状态用 `lnv_ui_builtin_state_`。直接比编号的地方对派生类不起作用，`ui.derived` 会发现。
- **以后给内置控件补一个它从前没有的回调时**，填满了回调的老派生类会变成“没填满”。这种回调只让写了标志的类继承，不参加登记时的检查。`ui_registry.c` 里有注释。
- **`ScrollArea` 的位置是 `double`，画的时候只把差值转成 `float`**。应用也要这样做：先减 `x`、`y`，再转 `float`。先转再减，从八百多万 DIP 起就会差半个 DIP（`float` 在那里只能表示整数）。
- **`lnv_scroll_area_set_content` 不发 `onScroll`**，也不打断正在进行的动作。
- **`default_rules` 还没有做**：给了就返回 `LNV_ERR_NOT_IMPLEMENTED`（第 2 部分）。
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

TESTS
