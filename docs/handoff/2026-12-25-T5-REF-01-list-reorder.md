# 交接：T5-REF-01 第 3 个 PR · 列表和表格里拖动换位置（RFC-0040 §5、§8.2、§8.3）

- **日期**：2026-12-25
- **分支**：`claude/T5-REF-01-list-reorder`（从 #476 的 `claude/KI-batch-widgets-2` 开；#476 合并后已并入 `main` 到 #488）
- **状态**：in progress（独立审查的意见已改，等 CI）
- **作者**：Claude

## 现在的样子

- `ListView`（含网格、横向）和 `TableView` 设 `canReorder = true`，用户就能拖动行换位置。先要调用一次 `lnv_app_enable_drag_drop` 或 `lnv_ui_enable_drag_drop`；忘了调用，第一次按下行时记一条警告（每个 `LnvUi` 只记一次）。
- **列表不改应用的数据**。换位置只有一个 `onDrop`：`items->list` 是自己，`place.index` 是放到第几行前面，应用用 `lnv_list_move_items` 移动自己的数组。没有 `onDrop` 就什么也不会动。
- 鼠标、笔、手指、键盘（Alt+方向键）、`lnv_ui_move_selected`、读屏的“前移”“后移”得到同一个 `onDrop`。放回原处不发。
- 拖动中模型有增删、移动、`RESET`，拖着的行和插入位置跟着走；拖着的行全没了才取消。
- 来源行变淡，插入线画在行与行之间，预览是被按下的那一行，多行时下面露出空白卡片的边，加数字。

| 文件 | 内容 |
|---|---|
| `src/ui/ui_list_move.c` | `lnv_list_move_items`，单独一个文件，不调用就不链接 |
| `src/ui/ui_reorder.c` | 列表和表格共用：拖哪些行、放在哪里、数据变化时跟着走、键盘和命令、预览的行、播报 |
| `src/ui/widgets/widget_list_view.c`、`widget_table_view.c` | 各一张 `LnvUiRowsHooks_`：行数、某一点是哪一行、某一行在哪里、选中的区间、生成和收回预览的行、滚动到某一行 |
| `src/ui/ui_drag.c`、`ui_drop.c`、`ui_drag_draw.c` | 没有人自己开始拖动时由列表开始；自己的行放进自己；多行预览 |

`TreeView`、`TabView`（第 4 个 PR）各填一张 `LnvUiRowsHooks_`，再在 `lnv_uidrag_rows_` 里加一行；树还要把下级算进“不能放进自己”。

## 需要知道的

- **所有能多选的列表和表格**：没有按修饰键、用鼠标或笔按下已选中的行，松开时才变单选，和有没有打开 `canReorder` 无关（RFC §16.1 第 4 条，写进了 `CHANGELOG.md`）。按住期间这一行被删掉，或者用键盘、代码改了选中的行，松开时就不再变。手指照旧一按下就单选，所以手指一次只能拖一行。
- **自己的行没有类型**：`type` 是 `""`，`data` 是 NULL。应用在 `onDragOver` 里用 `lnv_ui_drop_accept(ui, MOVE, "类型")` 点名时照给。
- **自己的行只有 `MOVE`**，不看修饰键。要在列表里拖动复制，应用不用 `canReorder`，自己写 `onDragPrepare`。
- 内置的列表和表格**没有用**公开的 `drag_items`、`drop_place`，用的是内部的 `LnvUiRowsHooks_`：区间直接借用选择集（1000 万行选中一半时不复制），预览要请委托生成一行，两个公开回调给不了。自定义控件仍然用那两个回调。
- **拖的是按下的那一行**，从按下时就记住：之后、开始拖动之前行有增删移动也跟着走，它没了就不开始。
- **行号都是模型里现在的行号**（审查后改）。列表把模型的变化攒到下一次更新，应用却拿行号查自己的数组。所以每个事件之前先把变化算进来，插入位置按用户看到的那一行找，再跟着走。算不清时（在模型或委托的函数里发命令；模型每次一问就变）不移动：命令返回 `LNV_ERR_BUSY`，松手当作没有放下。
- **放下之后滚到放下的第一行**；应用没有放在 `onDrop` 说的位置时不滚。那一行有一部分在 `padding` 里时也会滚几个像素，和键盘一样。
- 一个事件里，靠里的控件先改了模型，外面的控件拿到的仍是事件开始时的行号。
- 应用的回调里什么都可以做：模型在被问到键时改变，会重问，最多 4 次；还在变就当作不知道，只拖按下的那一行。每个入口都在 `test_widget_reentry.c` 里试过在每一次回调里销毁列表、换模型、再开始拖动。
- 四条播报的文字可以翻译：`lnv_ui_set_string_overrides`，编号 `LNV_UI_STR_DRAG_MOVED`、`_DRAG_DROPPED`、`_DRAG_REFUSED`、`_DRAG_CANCELLED`。英文没有做单复数（`"Dropped 1 items"`）。
- 插入线画在预览上面（第 2 个 PR 定的），线可能穿过数字。
- 表格设 `selectionMode = "none"` 时没有焦点行，所以 Alt+方向键不起作用。列表有。
- UI Automation 没有“移动”这种动作，所以 Windows 的读屏程序现在看不到“前移”“后移”，要用键盘。
- `player-demo` 打开了拖放，所以不再当“没有打开的程序”检查，换成 `layout-demo`。

## 顺便修的

- **KI-2045**：没有内存排队 `PROPERTY_CHANGED` 时没有人知道。现在 `lnv_ui_update` 返回一次 `LNV_ERR_OUT_OF_MEMORY`，并且还要再画一帧。`ui.style.variant_in_theme_oom` 里原来允许事件悄悄丢掉，断言改成“要么仍然报错，要么其余都对了”。
- **KI-2080**：没有 `item_key` 的表格，行插入、删除、移动后选中的是别的行。
- **KI-2082**：控件在 `semantics` 里销毁别的控件，返回的文字可能已经释放。
- **KI-2085**：表格在 `unbind_cell` 里换委托，旧委托之后还会被调用。现在拒绝。
- **KI-2087**：在正被销毁的控件里开始拖动，下一次更新读空指针（#473 起就有）。
- **KI-2086**（没有修）：模型在自己被问到时变短，列表和表格还会用旧的行号问它。
- **KI-2083**（没有修）：`lnv_list_view_set_selection` 选中 10 万个分散的行要 4.6 秒。
- **KI-2084**（没有修）：`ListView` 的 `overscan` 比 `padding` 小时，滚进 `padding` 里的行提前消失。
- **KI-2081**（没有修）：读屏让一行得到焦点，应用在焦点事件里销毁列表，仍返回 `LNV_OK`。
- 内置控件的回调表在空的地方截断：两个短的内部结构，成员的位置和类型在 `ui_registry.c` 里和公开的比较。
- `lnv_w_list_ranges_change_`（从列表里搬出来给拖动共用）：去掉了一段从来用不到的排序。
- `tests/cpp/core_unity.cpp` 加上 `path_ops.c`。
- `tools/docs/extract_guide_examples.py`：指南里的例子可以用 `typedef` 开头。
- `test_widget_reentry.c`（#476）：两个盒子叠在一起，指针从来碰不到后一半的视图；改成并排。

## 测试

`ui.reorder.` 93 个用例（审查后加了 29 个），按控件循环（列表、网格、横向、表格）；`ui.pro.reentry_*` 加了 3 个；`ui.drag.` 103 个。

| 完成标准 | 在哪里测 |
|---|---|
| `lnv_list_move_items` 和参考实现比 100 000 组，通知在副本上重放；没有内存 | `move_items_*` |
| 1000 万行选中一半，移动一次 | `ten_million_rows`，时间见“代价” |
| 来源行滚出去被回收；拖动中增、删、移动、`RESET`、换模型、换委托、销毁 | `source_scrolls_away`、`changes_while_dragging`、`random_drags`、`calls_that_destroy_the_list` |
| 鼠标、手指、键盘、命令、读屏得到同一个 `onDrop` | `every_way` |
| 从右到左、横向、网格、不等高、`both` | `grid_from_the_right`、`every_way`、`keys_in_a_grid`、`uneven_rows`、`places`、`marks` |
| 每次回调里销毁列表、换模型、再开始拖动 | `ui.pro.reentry_moves`、`reentry_move_actions`、`reentry_random_moves` |
| 审查后：行号总是模型里现在的 | `numbers_of_the_model`、`rows_come_before_the_drop`、`commands_inside_the_model`、`never_up_to_date`、`ended_while_rows_are_taken_in` 等 |
| 审查后：放下的行看得见；放到别处时不滚 | `said_where_they_went`、`put_elsewhere` |
| 没有打开的列表和以前一样 | 随机事件比较，见下 |

结果：

- **Windows（MSVC）**：Debug 的 `all` 编过；Debug 的 `ui.` 883 个、`layout.` 82 个、`transfer.` 5 个、`app.player_demo.functional`，D3D11、D3D12 的 `ui_` 图各 45 张，0 个失败。 Release 编了例子、`player-demo` 和 `lnv_ui_tests`，`ui.` 883 个，0 个失败。
- **Linux（Clang，ASan+UBSan+LSan）**：`ui.` 883 个、`layout.` 82 个、`transfer.` 5 个、`platform.host.` 44 个、`app.player_demo.functional`、Vulkan 和 GLES3 的拖动与换位置的图、合并成一个文件的版本，0 个失败；虚拟显示上的 3 个 `conformance.app.*` 通过。
- **GCC 发布配置**：整个编过（没有警告，含合并成一个文件的版本和 C++ 检查）；`ui.` 882 个（最后加的 `ui.semantics.ex.given_name_wins` 没有用 GCC 编过）、`layout.` 82 个、`transfer.` 5 个、`app.player_demo.functional`，0 个失败。
- **其他编译器**：改过的 `src` 用 NDK clang 按 C17（有、没有 `LNV_DEBUG`）和 C++17 检查过；改过的 43 个 C 文件用 clang-cl 按真实构建的参数检查过。
- **fuzz**：`ui_drop_input`、`drop_uri_list`、`drop_types` 各 180 秒，没有发现。这一项在并入 #488 之前跑的，审查后没有重跑。
- `check_repo.py`、`check_abi.py --check`、`known_issues.py check`、`check_registered_tests.py` 通过。
- **随机程序**（不在仓库里，ASan+UBSan，用最后的代码、没有跑过的种子）：
  - 在每一种回调里随机销毁、换模型、发命令、再开始拖动，核对每个行号都在模型里、键对得上：18 000 轮，其中 9 000 轮的来源在另一个界面里，0 个错误。
  - 按身份核对拖的是哪些行：6 000 轮；模型在列表填行时变化、马上松手：15 000 轮，放下 10 970 次，都在用户看到的那一行前面，拖的都是按下的那一行。0 个错误。
  - 落点和插入线的几何：3 000 轮，0 个错误。
  - 这些程序里仍会碰到 KI-2086（列表用旧行号问模型），单独计数，不算错误。
- **和 `main` 比行为**：（审查的修改之后重跑过）2000 组随机的指针、键盘、模型变化（184 万个事件、14 万次按下），没有设 `canReorder` 的列表、网格、表格，听到的事件和能问到的状态逐条相同，拖放打开与否都一样。能多选时有 1383 行不同；把“松开时才变单选”关掉再比，一行也不差。没有 `item_key` 的表格没有参加比较，KI-2080 有意改了它。
- **故意改坏**：新写的代码里 1166 处，每次改一处。发现 938 处，14 处编不过，214 处没有发现。没有发现的逐条看过，原因是：
  - 25 处是编译时的比较（`ui_registry.c`，两个短的回调表和公开的那张成员一致），运行测试看不出来；
  - 只影响错误提示的文字；
  - 赋初值，后面马上又赋；
  - 两处检查互相盖住，去掉一处另一处还在（例如 `single_on_release` 在按下和取消时都清）；
  - 只省事的检查：少问一次键、少做一次预览、少合并一次区间；
  - 要没有内存、正在销毁、模型为空才走到的保护；
  - 预览排版时临时换掉的视口和缩放，现有的行用不到。

- **审查后改的地方也故意改坏**：543 处，发现 445 处，1 处编不过，97 处没有发现。没有发现的逐条看过，除了下面这一类，原因同上：放下带文件的内容时，如果拖着的行在取内容的过程中没了，文件列表要释放；去掉这一句现在的用例看不出来（没有查泄漏）。看的过程中补了用例：列表正在填行时发命令，`accessibleName` 要压过控件自己起的名字，应用把行放到别处等。

写这些测试和改坏代码时发现并改掉的错，都在自己这个 PR 里：按下之后表格增删行会拖错行；模型每次被问都改变时会拖“零行”；预览画的是别的行；没有内存时命令返回 `LNV_OK`；被拒绝的命令让下一条命令一直返回 `LNV_ERR_BUSY`。

## 代价

Windows x64 Release，和分支离开 `main` 的地方（`4ca1f61d2`）比。“审查前”是 `9e473f72a`：

| 程序 | 审查前 | 现在 | 预算 |
|---|---|---|---|
| 没有打开（`hello-ui`） | 1148 B | 1744 B | 1 KB |
| 原来已经调用 `lnv_ui_start_drag` 的程序，再打开换位置 | 26 KB | 29 KB | 10 KB |
| 原来没有用拖动的程序 | 32 KB（另加第 2 个 PR 的窗口内拖动） | 35 KB | 10 KB |

- **三项都超了预算。**没有打开的部分，新代码 4.1 KB（列表 1.3、表格 0.9、事件 0.6、读屏 0.3 等），回调表截断省下 2.3 KB；审查后多出来的 0.6 KB 里，约一半是 KI-2082 的修复。打开以后：`ui_reorder.c` 15.1 KB、列表 4.2、表格 3.6、预览 1.8、投放 1.1、读屏 0.9、会话 0.8、事件 0.7。审查后多出来的 3 KB 分散在投放、读屏、会话、`ui_reorder.c` 和列表里，没有逐项量。大头是“模型在被问到时改变”“拖动中数据变化”“键盘和读屏走同一条路”；去掉检查才能到 10 KB，所以没有去掉。RFC §12 已改成实测值。
- `player-demo` 多 67 KB，因为它现在才第一次打开拖动。

1000 万行，选中一半（Release）：

| | 时间 |
|---|---|
| 一次 `lnv_ui_move_selected` 里列表自己的部分 | 平均 0.008 ms，最长 0.044（要求 1 ms） |
| 拖动中的一帧 | 平均 0.014 ms，最长 0.14 |
| 应用用 `lnv_list_move_items` 移动 1000 万个 4 字节的数组 | 1～5 ms，平均 2.0（复制 20 MB） |
| 同上，选中的是 1000 个分散的行 / 10 万个分散的行 | 3.2 ms / 14 ms |
| 同上，选中的是 16 段分散的大区间 | 23.6 ms（分 16 步，每步通知一次） |

后两行是在较早的 `c4ed175b5` 上量的，没有重量。

没有拖动时，一次指针移动的时间和之前没有差别（同一台机器交替跑，两边都是 6.5～7.3 µs，差别在噪声里）。

## 复核之后改的

`RESET` 之后又增删了行时，已经丢失的落点会被重新算出一个错的行号；松手时的那次 `onDragOver` 里这样做，`onDrop` 就会拿到它。现在丢失的落点一直是丢失的，当作没有放下（`ui.reorder.place_is_lost_for_good`）。登记了 KI-2088（两处少见的小问题和值得补的用例）和 KI-2089（表格的焦点，以前就有）。

## 没测的

- Android、iOS。macOS 的 CI 在 `6436d3667` 上跑过一次，合并之后的代码又在 `47b087c07` 上跑过（运行 51796858348，arm64，Debug 和 Release），`ui.*`、`layout.*` 和换位置的参考图都通过。三张换位置的 Metal 参考图来自那一次。和 D3D11 的逐像素比：1.9%～3.2% 的像素差 1/255 或 2/255（测试允许 2/255），另有一张 8 个像素差 3/255。审查后的修改没有改变这三张图：D3D11、D3D12、Vulkan、GLES3 的和参考图逐像素相同。
- 真实桌面上的拖动（RFC §16.2），等第 5 个 PR。
- 读屏程序本身：只测了语义动作和播报的文字。

## 接下来

1. 第 4 个 PR：`TreeView`、`TabView` 换位置，用同一张函数表；`ui.reorder.*` 的用例按控件循环，加上这两种。
2. 第 1 个 PR：Windows 的延迟剪贴板。
