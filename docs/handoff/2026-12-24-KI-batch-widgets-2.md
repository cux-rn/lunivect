# 2026-12-24 控件和动画的第二批问题：KI-2040、2042、2043、2044、2046、2047、2048、2049（Claude）

分支 `claude/KI-batch-widgets-2`。状态：Windows 和 Linux（ASan+UBSan）上测试通过；独立审查（PR #476）要求修改，已改完，待复核和 CI。各条的原因、修法和测试名写在 `docs/known-issues/` 里，这里只列要点。

## 修了什么

- **KI-2048**：控件的公共函数会调用应用的代码；应用在里面销毁这个控件，或换掉它的模型，函数继续用已释放的内存。`ListView`、`TreeView`、`TableView`、`PropertyGrid`、`ComboBox`、`DockSpace`、`Toast` 都改了。
- **KI-2043**：`lnv_ui_set_reduced_transparency` 在布局、绘制期间和格式化函数里返回 `LNV_ERR_PRECONDITION`，和其他函数一样。
- **KI-2042**：创建行时内存不足，下一次更新补上这一行。
- **KI-2046**：在 `filterable` 的输入框里打字时设 `editable`，再按 Esc，回到选中项的文字，不再变空。
- **KI-2044**：下拉列表的圆角、没有匹配项时提示文字的淡色，以前设错了类型，没有生效。`check_repo.py` 加了一条规则防止再出现。
- **KI-2049**：动画一开始就改了属性的值时，控件马上收到 `property_changed`；重放有延迟的动画，延迟期间不再显示旧值；处理函数又改了还没发事件的属性，`PROPERTY_CHANGED` 的旧值和次数都对。
- **KI-2040**：放完或取消了的动画，用 `lnv_anim_play`、`lnv_anim_seek` 重放，属性跟着动，`on_complete` 照常调用。
- **KI-2047**：行在布局途中改了已经排好的节点，下一帧就补上。

## 行为变化

- 公共函数执行途中控件被销毁，返回 `LNV_ERR_STALE_HANDLE`。`DockSpace`、`Toast` 的函数和 `lnv_property_grid_set_value` 保持原来的约定，返回 `LNV_OK`。
- 新模型拒绝订阅时，`ListView` 保留旧模型，以前是清空。
- `TreeView`、`TableView` 的 `create_item`、`create_cell` 返回 `LNV_ERR_OUT_OF_MEMORY` 时，`lnv_ui_update` 也返回它，和 `ListView` 一样。
- 布局途中有改动时，`lnv_ui_needs_frame` 在这一次更新后为真。列表按估计的行高排过以后，也会多要一到几帧，把行补齐。
- 下拉列表各行的圆角从 8 变成 5，跟随主题的 `radius.sm`，和菜单项相同。
- 无障碍操作执行期间，`lnv_ui_update` 返回 `LNV_ERR_PRECONDITION`；命令面板的 `query`、控件类的 `hit_test`、宿主的 `set_cursor` 里也一样。
- 树的模型变了、又没有内存重读时，`lnv_ui_update`、`lnv_tree_view_visible_count`、`lnv_tree_view_get_visible_node` 和对行的无障碍操作返回 `LNV_ERR_OUT_OF_MEMORY`，按键和点击这一次不起作用。
- 在回调里换主题时，没有内存记下旧主题，`lnv_ui_set_theme`、`lnv_node_set_theme` 返回 `LNV_ERR_OUT_OF_MEMORY`，主题不变。
- 已结束的动画用 `lnv_anim_retarget` 接着走，到了会再调用 `on_complete`。

公共接口没有增减，只改了注释。

## 和任务书不同的地方

KI-2044 的任务书写的是照代码里的数字设 6、4、0。实际上设置被拒绝后用的是主题的值（弹出层和各行 8、列表 5），不是直角；写死数字会盖过主题，高对比度主题的圆角都是 2。所以改为跟随主题：弹出层不变，各行 `radius.sm`，列表 0。参考图的差别是 80、67、80 个像素（允许 145）。

## 参考图

`ui_combo_toast_{light,dark,rtl}_100` 更新了 D3D11、D3D12、Vulkan（lavapipe）、GLES3（llvmpipe）。**Metal 的三张没有更新**，要从 macOS 的 CI 取；旧的参考图和新的画面差别在允许范围内，不会失败。

## 改到别人也在改的文件

- `src/ui/ui_layout.c`：加了一个 6 行的函数 `lnv_uilay_failed_`。
- `src/ui/ui_events.c`：加了 `lnv_uiev_forget_prop_change_`，并在 `lnv_uiev_flush_prop_changes_` 里调用一次，共 15 行。

## 测试

审查之前写的新用例都先在旧代码上失败，只有 `ui.viewports.without_a_main_frame` 例外：它防的是新代码出错，没有在旧代码上跑。审查之后写的，修毛病的也先在旧代码上失败；另一些是改坏之后没被发现才补的（`rows_refused`、`rows_selection_goes`、`rows_actions`、`rows_primary_changes`、`table_range`、`table_looks_for_its_rows`、`tree_*_memory`），它们在对应的改坏上失败。逐处改坏的结果：

| 问题 | 改坏 | 能发现 |
|---|---|---|
| KI-2048 | 51 | 28 |
| KI-2042、2043、2046 | 23 | 18 |
| KI-2044 | 4 | 4 |
| KI-2040、2049 | 36 | 36 |
| KI-2047 | 10 | 8 |
| 审查后改的（含 `check_repo.py` 3 处） | 96 | 85 |
| 审查报告点名的七条测试各自对应的 | 13 | 13 |

没有发现的几处：

- KI-2048 的 23 处：15 处是去掉某个公共函数的进出，函数里面还有一道“视图还在不在”的检查，两道去掉一道看不出来；2 处是那道检查自己；另外 6 处只影响公共函数读不到的状态，或者要在通知途中又换模型、又改选择。
- KI-2042、2043、2046 的 5 处：3 处在走不到的代码里，已删掉那段代码；2 处是结果一样的条件。
- 审查后改的 11 处，都读过代码，结果和不改一样，或者有另一道检查：
  - 动画 4 处：`lnv_anim_finish` 时没放完的动画少一次更新，`on_complete` 会补上；一个动画的回调里结束另一个，回来以后已经没有回调要跳过；通知重放时的两道重入保护，下一步也会做。
  - 列表和表格 4 处：换模型总会清掉选中的行，所以“模型换了没有”和“行换了没有”有一个就够（两处）；没有 `index_of_key` 的模型每次 `RESET` 都清空选择；回收所有行之后恢复排队标志，没有找到会嵌套到这里的情况。
  - 树 3 处：换模型时展开的节点已清空，循环下一次就停；测量失败时这一轮不再排列；对行的无障碍操作先读这一行的信息，那里已经返回内存不足。
- KI-2047 的 2 处：独立窗口关掉时它的弹出层先关掉，“窗口还在不在”的检查走不到；没有只留下测量标记的情况。

KI-2048 另外的数据：

- 89 种调用，每种让应用在第 1、2、3……次被调用时做 9 种破坏，共 5985 种情况，ASan 下 0 错。
- 随机测试 3000 段，ASan 下 0 错；修之前 300 段里有 79 段出错。

KI-2047 会不会让界面一直要更新：在每个不开窗口的界面测试和 `golden.d3d11.ui_` 的每个界面销毁前，用临时代码空跑更新，共 8805 次，最多 6 次更新后停下。

合并 `origin/main`（`e4b0ffcdd`）之后跑的：

- Windows（MSVC）：完整构建通过。不开窗口的界面测试 605 个、`lnv_anim_tests` 21 个、`lnv_layout_runtime_tests` 81 个，0 失败。
- Windows：`golden.d3d11.ui_`、`golden.d3d12.ui_` 各 39 个，`golden.d3d11.r2d` 16 个，`render2d.d3d11`、`render2d.d3d12` 各 76 个，0 失败。
- Linux（WSL，clang，ASan+UBSan，设置同 CI）：同样的界面、动画、布局测试 0 失败；`render2d.vulkan` 76 个、`golden.vulkan.ui_` 39 个（lavapipe）、`golden.gles3.ui_` 39 个（llvmpipe，没有开泄漏检查）0 失败。
- gcc `-O2` 对改过的模块和测试没有警告。`check_repo.py`、`known_issues.py check`、ABI 检查通过，生成文件没有变化。

没有测：macOS、Android、iOS；Linux 的 TSan；会开窗口的测试（平台、应用、剪贴板、拖放、托盘、对话框）；Metal。

## 独立审查后改的

审查报告列了 16 条，逐条核实，除第 15 条都改了。编号是报告里的。

| 条 | 改了什么 |
|---|---|
| 1 | 无障碍操作整个函数包一次，应用在里面销毁控件不再用到已释放的内存（KI-2048） |
| 2 | `ListView` 换模型、换 delegate 时，旧模型的通知先排队，不再留下多余的行 |
| 3 | 减少动态效果或时长为 0 时，`lnv_anim_play` 显示终点，不是起点 |
| 4 | 应用在模型的函数里换掉模型，树马上停止问旧模型；表格、列表的同类地方一起改了 |
| 5 | 命令面板的 `query` 也在保护之内；其余调用处的清单见下一节 |
| 6 | KI-2063：按 Delete 删行后留下叠着的旧行 |
| 7 | 已取消的 `FORWARDS` 动画再 `finish`、`cancel`，不再调用应用的回调 |
| 8 | 阴影、滤镜这类列表动画，时长为 0 时换掉正在显示的值，控件也收到通知 |
| 9 | `lnv_anim_retarget` 让已结束的动画继续时，和 `lnv_anim_play` 一样重新开始计 |
| 10 | `LNV_PROP_DURATION_MS`、`LNV_PROP_SEVERITY` 没有控件使用，注释写明 `Unused`；没有类型注释本身就是检查错误；不认得的写法写进脚本说明 |
| 11 | 树展开途中换了模型，不再把旧节点记进新模型；`lnv_table_view_commit_sort` 途中换了模型，`*out_committed` 是 `false`；列表读选中行的键时选择又变了，重新读 |
| 12 | 树重读时没有内存，保留原来的行，下次再读，`lnv_ui_update` 返回 `LNV_ERR_OUT_OF_MEMORY`（KI-2042） |
| 13 | 头文件写明模型只在真的变了时通知；树的模型每次被问都通知时，记一条警告，每个树一次 |
| 14 | KI-2064：`PROPERTY_CHANGED` 的 `new_value` 指向已释放的内存 |
| 15 | 没有改，登记 KI-2066，原因写在里面 |
| 16 | KI-2065：回调里换下来的主题留到最外层回调结束再释放 |

改的时候又找到两个以前就有的问题，都修了：

- **KI-2067**：模型在自己的 `count()` 里加行并通知，列表把这几行算两次。
- **KI-2068**：应用在自己控件的 `hit_test` 或宿主的 `set_cursor` 里销毁节点，命中测试还在用它们。

第 1 条和报告建议的不同：无障碍操作做完了就返回 `LNV_OK`，即使节点随后没了（例如“关闭”按钮销毁对话框），已有的测试这样要求。只有列表、树、表格的行，在视图没了时返回 `LNV_ERR_STALE_HANDLE`。

报告里“没发现、又真的会坏的”七条测试都补了，把对应的地方改坏都会失败。

审查者的 14 个探针在改后的代码上重跑过，报告里说有问题的都好了。仍然报出来的几处不是这次的问题：

- `p3`、`p4` 里 `DockSpace` 的内容被应用从外面销毁后，内部校验不通过；改之前和 `main` 上一样。
- `p3` 的“表格 `set_model` 途中做无障碍操作”：操作选中了新模型的一行，这是应该的，探针不认。
- `p9`：探针的处理函数每次收到 `property_changed` 都把控件换到另一个父节点，自己停不下来，报告里已说明。
- `p10`：不定高列表在内存不足之后，视口以外少排几行，看得见的部分是满的；树变空的 6 处没有了。
- `p12`：模型每次被问都通知时不会停下来，这是第 13 条，头文件已写明，并记一条警告。

## 界面库直接调用应用函数的地方

2026-12-24 按代码逐个看过（`src/ui/*.c`、`src/ui/widgets/*.c` 里所有通过函数指针的调用）。规则是：调用时 `ui->callback_depth` 大于 0，或者节点此时不可能被销毁。

| 应用给的函数 | 在哪里调用 | 怎样受保护 |
|---|---|---|
| 列表、树、表格的模型和 delegate | 各控件的公共函数、输入、无障碍操作、布局、绘制 | 公共函数和无障碍操作用 `lnv_ui_begin_call_`；输入由事件分发抬高；布局整轮抬高 |
| `PropertyGrid` 的 `LnvPropertySource`、下拉框的 `format_item` | 同上 | 同上；格式化和计数时还禁止修改界面 |
| 命令面板的 `query`、`execute` | 公共函数、按键、无障碍操作 | `query` 自己抬高（这次加的）；`execute` 只从按键和无障碍操作里调用 |
| 事件处理函数、命令、快捷键监听、富文本链接、动画回调、发到界面线程的任务 | 分发处 | 分发处抬高 |
| 布局文件里按名字登记的处理函数 | 事件处理函数里 | 事件分发抬高 |
| 控件类的 `init`、`fini`、`event`、`property_changed`、`semantics`、`semantic_*` | 各自的调用处 | 调用处抬高；销毁节点时的 `semantic_virtual_children` 由四处调用者抬高 |
| 控件类的 `hit_test` | 命中测试 | **以前没有**，KI-2068 |
| 控件类的 `measure`、`arrange`、`draw`，`Canvas` 的绘制函数 | 布局、绘制 | 这时销毁和修改都被拒绝 |
| 绑定的模型、转换函数，无障碍的观察者 | 各自的调用处 | 调用处抬高；销毁整个界面时除外，那时节点已经没有了 |
| 宿主的 `set_cursor` | 换光标 | 从分隔条里调用时有，`lnv_uiev_set_cursor_` **以前没有**，KI-2068 |
| 宿主的剪贴板函数 | 文本框的按键和右键菜单 | 事件分发抬高；之后重新核对选择范围 |
| 宿主的窗口、输入法函数 | `ui_tree.c` | 调用处抬高 |
| `LnvUiDragHost` 的 `prepare`、`start`、`cancel`（#473） | `ui_drag.c` | 没有抬高：`start` 按设计可以在里面更新界面。调用之后只看拖动的记录和它的序号，不再用节点 |
| 宿主的 `request_frame`、`LnvStore` 的订阅者、菜单模型的观察者 | | 调用时没有拿着界面的节点；菜单模型有自己的计数 |

## 没有修，已登记

- KI-2045：内存不足时 `PROPERTY_CHANGED` 事件会丢。在 `src/ui/ui_events.c`，拖放的分支正在改这个文件，按任务书留着。
- KI-2066（新）：布局、绘制期间调用 `lnv_anim_seek`、`finish`、`cancel`，属性当场就变（审查第 15 条）。
- KI-2069（新）：没有选中行时按 ↓，表格和树选中第二行，`ListView` 选中第一行。
- KI-2059（新）：大小固定的 `Panel` 里，子节点的 `hAlign`、`vAlign` 没有作用。下拉列表各行的文字因此比中间高约 3 个像素。修了会改变不少界面的外观，要单独做。
