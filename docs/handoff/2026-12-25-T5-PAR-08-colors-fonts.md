# 交接：T5-PAR-08 · 颜色和字体的选择（RFC-0041 §8、§9）

- **日期**：2026-12-25
- **分支**：`claude/T5-PAR-08-pickers`（从 `claude/T5-REF-01-list-reorder` 开，已并入 `claude/T5-PAR-07-pickers`，PR 叠在后者上）
- **状态**：in progress（代码已完成，等审查；Metal 参考图还没有；未在 macOS、Android、iOS 上测试）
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

## 顺便修的和登记的

- **KI-2120**（修了，**会改变现有程序的样子**）：Linux 上按名字找字体，只拿 fontconfig 给的第一个名字比较。用户语言是中文、日文、韩文时，第一个是本地名字，所以按英文名写的 `fontFamily` 找不到，换成了别的字体。现在任何一个名字相同就算找到：以前没有生效的字体名字会开始生效。
- **KI-2113** 第 1 条（修了）：集合释放时，把只剩缓存在用的字体文件放掉。
- **KI-2121**（没有修，低）：Windows 上同一个可变字体文件里的几个字族画出来一样。
- **KI-2122**（没有修，低）：可以打字的 `ComboBox` 的 `tabIndex` 不起作用。

## 代价

@@SIZE@@

内存：Windows 上 297 个字族逐个加载、全都留着时峰值 150.2 MB，释放后剩 0.4 MB，这是没有分集合时会一直占着的量。`FontPicker` 滚过 200 个各 575 KB 的字族（共 114.9 MB）时最多占 28.6 MB，同时最多两个集合；关上后剩 1.5 MB，和字体大小无关（弹出层、行、字形图）。

## 测试

@@TESTS@@

## 没有做的、没有测的

- 屏幕取色、CMYK、色板的编辑（RFC §12）。
- macOS、iOS 的字族列表按苹果文档写，没有编译过、没有跑过。Android 的编译过，没有在真机上跑。
- 讲述人和 NVDA 没有听过。
- 触摸：和现有的 `ComboBox`、`Slider` 走同一条路，没有在真的触摸屏上试。
