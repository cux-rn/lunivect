# 交接：T5-PAR-08 · 颜色和字体的选择（RFC-0041 §8、§9）

- **日期**：2026-12-25
- **分支**：`claude/T5-PAR-08-pickers`（从 `claude/T5-REF-01-list-reorder` 开，已并入 `claude/T5-PAR-07-pickers`，PR 叠在后者上）
- **状态**：in progress（代码和独立审查都已完成；在 Windows、Linux、macOS 上测过，未在 Android、iOS 上测试）
- **作者**：Claude

## 现在的样子

- `ColorPicker`：平面（饱和度、明度）、色相、不透明度、`#RRGGBB`、一排自选的颜色。`ColorWell`：按钮，点开是同一个面板。
- `FontPicker`：列出电脑上和应用自己的字体，每一行用自己的字体写，可以打字筛选。
- 三个都不在 `LNV_WIDGETS_*` 里，不注册就不进程序；`check_drag_zero_link.py` 检查 `hello-ui` 和 `layout-demo`。

| 文件 | 内容 |
|---|---|
| `src/ui/widgets/widget_color_picker.c`、`.h` | 面板；`.h` 是给 `ColorWell` 用的内部函数 |
| `src/ui/widgets/widget_color_well.c` | 按钮和弹出层 |
| `src/ui/widgets/widget_font_picker.c` | 列表、预览、后台线程 |
| `src/ui/widgets/widget_combo_box.c` | 内部的口子 `LnvWcbExtra_`（`widget_common.h`）：条目、筛选、行由别的控件给 |
| `src/text/font_list.c` | `lnv_font_family_list_create` 等 |
| `src/ui/ui_events.c` | Esc 从有焦点的控件往上问（`lnv_uiev_focused_wants_escape_`） |

## 需要知道的

**颜色**
- 面板里存的是没有取整的 HSV，`color` 是取整后的 8 位。程序写回同一个颜色时面板不动，所以拖到灰、黑再拖回来，色相不丢。
- 平面是一张 2×2 的图，拉伸后和公式逐点相同（有用例比较）。它在色相改变时更新，不在画的时候更新。
- `showAlpha` 为假时，用户改颜色不改变原来的不透明度。
- 弹出层里先问有焦点的控件要不要 Esc，再问它的上级，到弹出层的根为止：打了一半的颜色第一次 Esc 丢掉，第二次关弹出层。普通 `Dialog` 里放 `ColorPicker` 也一样。

**字体**
- 预览的字体放在单独的集合里（`LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS`），每 24 个字族换一个，**只给看得见的行加载**：`ListView` 在上下各多准备一屏的行，这些行不加载。开新集合时，看不见的行的预览全部放掉，否则一个预览就会留住整个旧集合。
- 后台线程只调用 `text.h` 里标着 `@thread any` 的函数，和 `lnv_ui_post`；不碰 `LnvUi`。集合在界面线程上创建。
- 关闭弹出层不等线程，销毁控件时等它读完手上的那一个。已经投递、还没有执行的任务在销毁时从队列里拿掉。
- 没有线程的平台（或者线程建不起来）在 `lnv_ui_update` 里加载，每帧 4 ms，至少一个。
- `family` 不在这台电脑上时排在列表最前面，不改写。选了别的以后，下次打开列表时去掉。
- 名字比较不分大小写，只折叠 ASCII（和 `CommandPalette` 相同）。
- 设 `family` 时还没有挂到有 `lang` 的地方，第一帧显示的是引擎默认语言的名字，下一帧换过来。
- 读屏看到的是里面的 `ComboBox`。`FontPicker` 自己的节点带 `LNV_UI_NODE_FLAG_FRAME`，不在语义树里；以后别的控件套控件也可以用。

**`LnvWcbExtra_` 比 RFC 起草时多四个成员**（`count`、`text`、`before_open`、`open_changed`），RFC §9.3 已更新：条目不用再复制一份给 `ComboBox`，不需要另外的 `items`。

- 颜色的文字框固定从左到右：在从右到左的界面里，`#A855F7C8` 会显示成 `A855F7C8#`。

## 顺便修的和登记的

- **KI-2120**（修了，**会改变现有程序的样子**）：Linux 上按名字找字体，只拿 fontconfig 给的第一个名字比较。用户语言是中文、日文、韩文时，第一个是本地名字，所以按英文名写的 `fontFamily` 找不到，换成了别的字体。现在任何一个名字相同就算找到：以前没有生效的字体名字会开始生效。
- **KI-2113** 第 1 条（修了）：集合释放时，把只剩缓存在用的字体文件放掉。
- **KI-2121**（没有修，低）：Windows 上同一个可变字体文件里的几个字族画出来一样。
- **KI-2122**（没有修，低）：可以打字的 `ComboBox` 的 `tabIndex` 不起作用。
- **KI-2123**（没有修，低）：`ComboBox` 打开期间改变宽度，列表保持原来的宽度；第一次布局之前就打开时是 180 DIP。

## 独立审查之后改的

都有先失败的测试：

- **`FontPicker`：换掉界面的字体以后仍然引用旧字体**。应用用内存里的字体、列表开着（或刚关上，后台线程还在读）时换字体并释放旧的，会读到已经释放的内存。现在 `lnv_ui_set_fonts` 直接通知控件：等线程停下、放掉全部预览和集合，再重新列字体（`font.other_fonts`，12 种情况）。`lnv_ui_set_fonts` 因此最多等一个字体读完。第一次的改法靠测量时发现字体换了，被折叠或拿下树的控件不测量，仍然会读到；复核时查出，已改。
- **双向绑定的模型在 `set` 里当场写回的值被当成控件自己写的**：`FontPicker` 显示的和属性不一样，`ColorWell` 按 Esc 会盖掉它（`*_model_answers_at_once`）。模型在 `set` 里关掉弹出层时，`onValueCommitted` 等 `onChange` 发完再发（`well_model_ends_the_choosing`）。旧控件里同样的写法登记为 **KI-2108**。
- `ColorWell`：`open = true` 因为内存不够被拒绝以后，用户再打开时 `open` 停在 `false`；弹出层被程序销毁以后打不开。
- **`FontPicker` 上写 `tabIndex = -1` 不起作用**：控件把自己的 `tabIndex` 先写成 −1，应用再写 −1 就不是一次改变。现在 Tab 跳过带 `LNV_UI_NODE_FLAG_FRAME` 的节点，控件不改写自己的 `tabIndex`，应用读回来的就是写进去的（`font.tab_order`）。审查者的补丁是把控件自己的值换成 `INT32_MIN`；没有用它，因为应用会读到这个值。
- **拖动颜色时控件被停用，或者程序写 `showAlpha = false`，已经改掉的颜色没有人确认**：现在各发一次 `onValueCommitted`。停用时框架在下一次更新里取消拖动，那时发；收起透明度条时等松开再发，因为写属性不能发事件。另一根手指接管拖动时也先确认前一根的（`color.drag_escape`、`color.other_finger`）。
- **打字打到一半时销毁控件会发事件**，绑定的模型也会被写：`ColorPicker` 和 `FontPicker` 都是。销毁一开始整个子树就带上 `LNV_UI_NODE_FLAG_TEARDOWN`，看到它就不当作“离开”（`*.destroyed_while_typing`）。例外：控件在程序自己的弹出层里、销毁的是弹出层的内容时，`lnv_node_destroy` 会先关弹出层，那仍然算离开。这个例外和旧控件里同样的问题登记为 **KI-2125**。
- 审查者改坏 62 处，原有的用例发现 38 处。只有审查者的探针能发现的 8 处现在都有用例，改坏时失败，还原后通过（`font.destroyed_by_a_task`、`font.closed_in_a_system_font`、`text.font_list.names_outside`、`color.other_finger`、`color.swatches`、`color.well_composing`、`color.semantics`）。**剩下 16 处仍然没有用例会失败**：8 处是多余的保险或只影响快慢；6 处会有差别（正在读时又要了新宽度；后台任务投递失败、交不出去；没有内存时新列表留了下来；看不见的行留住旧集合；很短的 `OS/2` 表）；2 处审查时没有判定（销毁以后还发确认事件；别的线程看光栅化的缓存，要用 TSan）。
- 这次新写的代码另外改坏 7 处，全部有用例会失败。
- 最后一轮复核（`367a3cb50`）又查出三处，用审查者的补丁改掉，都有先失败的用例：另一根手指按在透明度条上、而前一根的 `onValueCommitted` 处理函数收起了它时，看不见的透明度会被改（`color.other_finger`）；`ColorWell` 的弹出层被关掉又当场打开，或者模型拒绝关闭时，选的颜色永远不确认（`color.well_opened_again`）；没有内存给行名排版、预览却还在时，整帧作废（`font.drawn_without_memory`）。
- 上面“没有判定”的 2 处查清了：销毁以后还发确认事件是多余的保险，没有差别；别的线程看光栅化的缓存，`text.font_list.threads` 现在让界面线程同时光栅化，TSan 下能发现。
- 登记没有修的：**KI-2109**（销毁有焦点的节点时，处理函数把它挂回去；以前就有）、**KI-2124**（没有内存时两处不重试；两种葡萄牙语、两种塞尔维亚文字分不开；先注册 `ColorWell` 再注册 `LNV_WIDGETS_BASIC` 时的两条日志）。

## 代价

MSVC Release x64，代码加只读数据：

| | 预算 | 实测 |
|---|---|---|
| 不用这些控件的界面程序（`hello-ui.exe`） | 和日期那一半合计约 1 KB | 0.5 KB，合计 2 KB |
| 列出字族 | 3 KB | 6.1 KB |
| `ColorPicker` | 20 KB | 19.5 KB |
| `ColorWell`（不算 `ColorPicker`） | 8 KB | 5.0 KB |
| `FontPicker`（不算 `ComboBox` 和列出字族） | 11 KB | 12.4 KB |

- 列出字族超出一倍，是选语言和读应用字体里本地名字的代码，用到才链接。
- `ComboBox` 开了口子，反而小了 1.4 KB：取条目的两个函数以前在二十来处内联，现在只有一份。
- 第一次量的时候 `hello-ui` 大了 6.8 KB，几乎都是内联造成的（`dw_extract_font_blob` 出现了两份）。以后改 `platform_win.cpp` 和 `widget_combo_box.c` 时留意链接映射。

内存：Windows 上 297 个字族逐个加载、全都留着时峰值 150.2 MB，释放后剩 0.4 MB，这是没有分集合时会一直占着的量。`FontPicker` 滚过 200 个各 575 KB 的字族（共 114.9 MB）时最多占 25.1 MB，同时最多两个集合；关上后剩 1.5 MB，和字体大小无关（弹出层、行、字形图）。

## 测试

- **通过的平台**：Windows 11（MSVC Debug 完整构建，整个 `ui.` 949 个和 `text.` 48 个；会开窗口的测试没有跑；Release 只编了示例和画廊，跑了链接检查）；Linux（ASan+UBSan+LSan；TSan 只跑了 `ui.widgets.font.`、`ui.widgets.color.` 和 `text.`）；GCC 单文件版、clang-cl 和 NDK clang 的语法检查。
- **用例**：`ui.widgets.color.` 28 个，`ui.widgets.font.` 21 个（200 个字族占的内存只在 Linux 上量），`text.font_list.` 11 个，`layout.runtime.color_and_font`，`a11y.win32.color_and_font_controls`（隐藏窗口，用真的 UI Automation）。没有内存时的用例让每一次分配各失败一次。
- **打散的事件**：`ui.matrix.*`（在每一种事件里销毁自己）和 `ui.events.invariants` 里加了这三个控件。
- **参考图**：D3D11、D3D12、Vulkan（lavapipe）、GLES3（llvmpipe）各 6 张，四种后端最多差 2/255。Metal 的 6 张取自 macOS CI（运行 51746938161，`ui_font_picker_dark_150` 取自 51796858348），和 D3D11 比最多有 1 个像素差 3/255。
- **故意改坏**：第 1 步 15 处、第 2 步 44 处、`FontPicker` 40 处，在 WSL 里用没有权限的用户跑。留下来的每一处都有用例会失败；5 处证明是多余的代码，已删。其间发现一个真的错误：预览的位置没有被重新用，每打开一次列表就多出一些，已修。

## 没有做的、没有测的

- 屏幕取色、CMYK、色板的编辑（RFC §12）。
- macOS 在 `47b087c07` 上完整跑过（运行 51796858348，arm64，Debug 和 Release）：只有 `golden.metal.ui` 失败，缺的就是 `ui_font_picker_dark_150` 这一张参考图，已从这次运行里取来。之后只改了一个日期测试和文档。没有在真的 Mac 上开着窗口试过。
- iOS 的字族列表和 macOS 是同一份代码，没有编译过。Android 的编译过，没有在真机上跑。
- 讲述人和 NVDA 没有听过。
- 触摸：和现有的 `ComboBox`、`Slider` 走同一条路，没有在真的触摸屏上试。
