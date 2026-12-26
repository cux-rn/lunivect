# 交接：T5-REF-01 第 9 个 PR · 文字框的拖放（RFC-0040 §8.4）

- **日期**：2026-12-26（12-27 写完）
- **分支**：`claude/T5-REF-01-text-drag`（从 `main` 的 `108c44309` 开，含 #509）
- **状态**：in progress（等审查和 CI）
- **作者**：Claude

## 现在的样子

打开了拖放的程序里，`TextField`、`TextArea` 不用写代码就能：

- 按住选中的文字拖走。同一个框里和自己程序的别的框之间是移动，按住 Ctrl（macOS 是 Option）是复制，拖到别的程序总是复制。
- 收下拖来的文字：插入符跟着鼠标走，松手插在那里，规则和粘贴一样，两边各是一步撤销。
- 拖到边上自动滚动。手指长按选中的文字提起。
- `textDrag = false` 全部关掉。应用自己的 `onDragOver`、`onDrop` 先问，没有说 `handled` 才由控件插入。

可编辑的 `ComboBox`、`ColorPicker` 的十六进制框里面就是 `TextField`，跟着就有。**`SpinBox`、`DateTimePicker` 既不收文字，也不能粘贴**：它们自己存输入的字，没有插入符和选区，留给以后。

| 文件 | 内容 |
|---|---|
| `src/ui/ui_drag_text.c`（新） | 两个控件公用的全部逻辑：按下以后等不等、是不是按在底色上、开始拖、插入符在哪里、放下、移动、来源删不删 |
| `widget_text_field.c`、`widget_text_area.c` 末尾的 “Dragging text” | 每个控件的一张小表 `LnvUiEditHooks_`：选区、底色、位置、读、写。控件的事件处理没有改 |
| `ui_events.c` 的 `lnv_uiev_ask_class_` | 事件到控件之前问一声 `text_event` |
| `ui_drop.c` 的 `lnv_uidrag_wants_`、`lnv_uidrag_deliver_` | 归应用还是归控件 |
| `ui_drag_draw.c` 的 `lnv_uidrag_make_text_` | 预览：现有的卡片里放一个 `Text` |

## 需要知道的

- **按在选区上时，控件根本没有收到按下。** 拖放代码先留着，等清楚没有人拖（松手、`onDragStart`、长按），再用原来的位置把按下补给控件，后面全是控件原来的代码。所以没有打开拖放的程序一点没变，打开以后除了“晚一点取消选区”也没有别的不同。
- **来源删不删，看目标多了多少字**，不只看放下的地方是不是那几个字。随机程序找到过：目标满了，只放进 `a`，后面本来就是 `b`，看上去 `ab` 都在，来源就删错了。用例是 `ui.text_drag.max_length`、`ui.text_drag.limit_of_a_handler`。
- **来源删完再看目标里的文字还在不在，不在就放回来源**（`lnv_uidrag_text_gone_`、`lnv_uidrag_text_stayed_`）。两个框可能显示同一份内容，怎么绑定的猜不全：前两版事先判断哪些绑定危险，两次审查各查出一种漏掉的。以后别的控件要做“先改别处，再改自己”，也照这个办法。规则在 RFC §8.4。
- “取模型的新内容”用的是更新里的同一个函数 `lnv_uibind_flush_`，它不能套着自己运行：谁调用谁先看、再设 `bind_flushing`。正在取的时候碰上拖动结束，就当作说不准。
- 放回去时没有内存，文字留在 `LnvUiDrag_.owed`，每次更新再试。
- **同一个框里移动是一次替换**：两段字对调位置，字数不变，所以不看 `maxLength`，撤销也不看（`LNV_TE_EDIT_MOVE`）。`TextField` 别的撤销仍然受 `maxLength` 限制（KI-1102），`TextArea` 从来不受。
- **新的内置属性要在 `ui_registry.c` 的 `lnv_uireg_builtin_props_` 里手写一行**，生成工具不管。漏了不会报错，属性会得到一个 0x10000 以上的编号，`LNV_PROP_...` 全部失效。现在 `ui.text_drag.property_numbers` 检查所有内置属性。
- 拖进十六进制框的颜色是插在原来的颜色旁边的，和粘贴一样；要替换就先选中再粘贴。
- 在很长的文档里移动超过约 8 MB，撤销记录全部清空，没有改（KI-2164）。
- 发现一个以前就有的问题，没有改：文字变了以后告诉输入法的插入符位置是旧的（KI-2163）。

## 体积

没有打开的程序多 0.6 KB，打开的多 13.0 KB，预算是 3 KB；架构师接受了审查以前的 10.5 KB，多出的 2.5 KB 是两个框显示同一份文档时不丢文字。**没有登记文字控件的程序打开拖放，多 25.4 KB**：拖放代码直接引用两个控件的函数表，连带把它们的一部分带了进来。列表、树、表格也是这样。改成登记控件时挂上去的话，每个有文字控件而没有打开拖放的程序要多约 2.6 KB（只挂控件的函数表）或约 10 KB（全挂），所以只写下来，没有做。明细在 RFC §12。

## 测试

`tests/ui/test_ui_drag_text.c`，54 个用例 `ui.text_drag.*`。大多数对两个控件各跑一遍；包括键鼠、手指、撤销重做、双向文字、表情、折行、滚动、缩放 1.5、右到左的框，和任务书的每一条。旧的用例一条没有改。

- **随机程序** `ui.text_drag.random`：三个框，随机的文字、选区、粘贴、拖动、撤销重做，和一个字符串模型对。提交的是 60 个程序；本机跑过 2500 个。
- **模糊测试** `ui_drop_input`：加了两个文字框（有时绑定同一个字段）、任意字节的内容、在 `onDrop` 里换文字和锁住控件的处理函数。本机 7 分钟，8.4 万次。
- **参考图**：`ui_text_drop_light_100`（插入符跟着鼠标）、`ui_text_drag_dark_150`（拖着选中的文字），D3D11、D3D12、Vulkan、GLES3；Metal 的两张由 macOS CI 生成，看过。
- **故意改坏** 94 处，用例全部发现。
- 审查者的随机程序（两个窗口、六个框）在改过的代码上又跑了 6600 个，没有丢字；同一份文档时每一次分配都失败一遍，1527 种，没有丢字（以前 6 种）。

写用例和检查时查出来、已经改了的错误，都有固定的用例：

| 错误 | 用例 |
|---|---|
| 目标满了，只放进一部分，而后面的字碰巧一样：来源误删，丢字 | `max_length`、`limit_of_a_handler` |
| 应用在 `onDrop` 里把文字换短、又没有说 `handled`：没有初始化的内存进了控件 | `other_text_in_drop` |
| 来源在途中变成只读或禁用，仍然被删 | `source_is_locked` |
| 来源只许移动，却听到“复制” | `from_other_programs` |
| `textDrag` 没有内置编号，设了没有用 | `property_numbers` |

审查和改审查意见时又查出来的：

| 错误 | 用例 |
|---|---|
| 两个框双向绑定同一个字段，在它们之间拖：文字没了，撤销也找不回来 | `same_document`、`same_document_random`、`same_document_in_windows` |
| 同上，松手时恰好一次内存不够：`TextArea` 没有写进模型，来源照删 | `same_document_without_memory`（每一次分配都试） |
| 同上，目标是可编辑的 `ComboBox`，离开时才写模型 | `same_document_in_combo_box` |
| 同上，目标是单向绑定，从来不写 | `target_binds_one_way` |
| 同上，来源拿不到模型的新文字，或者被 `maxLength` 截短 | `source_is_behind` |
| 没有删来源，`onDragFinish` 却听到“移动” | `same_document_in_combo_box` |
| `TextField` 组字时，插入符画错位置 | `no_line_while_composing` |

第二轮审查以后换成“删完再看”，又查出来的：

| 错误 | 用例 |
|---|---|
| 布局里 `text = bind "doc"` 的框显示来源写的字段，走的是代理模型：文字没了 | `layout.runtime.drag_text`、`same_document_by_another_name` |
| 列表的行显示同一份内容，文字由委托填进去：文字没了 | `into_a_row_of_the_same_document` |
| 模型先存好、晚一点才通知，目标是单向绑定、`ComboBox` 或另一个 `LnvModel`：文字没了 | `models_that_say_it_late` |
| 模型会改写文字（转成大写），移动变成复制 | `model_with_its_own_spelling` |
| 放下时没有内存记住来源原来的样子，来源就不再核对，照删 | `goes_back_without_memory` |

## 没有测的

- 真实的鼠标、手指、笔；真的别的程序（记事本、浏览器）拖进来和拖出去。
- Android、iOS。macOS 上跑过一次全部测试，只差两处测试自己的错误，改了以后还没有再跑：移动的修饰键在那里是 Command；链接检查把苹果的链接器列出的错误文字当成了代码。
- Linux 上从别的程序拖进来还没有做（第 6、7 个 PR），窗口里的拖动测过。
