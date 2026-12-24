# 2026-12-24 控件和动画的一批问题：KI-2009、2012、2017、2019、2021、2041、397、399（Claude）

分支 `claude/KI-batch-widgets`。状态：Windows 上测试通过，待 CI 和独立审查。各条的原因、修法和测试名写在 `docs/known-issues/` 里，这里只列要点。

## 修了什么

- **KI-2009**：销毁属性动画的句柄，或用 `lnv_anim_seek` 跳到末尾，属性回到底值，不再停在半路。
- **KI-2019**：内存不足时设 `variant`，按钮保留旧的样式类，并返回 `LNV_ERR_OUT_OF_MEMORY`。
- **KI-2041**（做 KI-2019 时发现）：列表、树、表格的行里，主题给的 `variant`、`checked` 现在有效。同时修好一处崩溃：`bind_item` 里销毁列表自己。
- **KI-2017**：40 个会改变界面的函数在布局、绘制期间和格式化函数里照常生效，现在和其他函数一样返回 `LNV_ERR_PRECONDITION`。
- **KI-2012**：旋转的子树里裁剪套到 8 层，整帧画不出来。现在图层用完后按外接矩形裁剪，内容照画。
- **KI-2021**：控件在 `property_changed` 里移动自己，样式有时停在旧位置的值上。#464 审查的随机测试剩下的 2 段就是这个。
- **KI-399**：内存不足时设 `editable`、`filterable`，以前返回 `LNV_OK` 而输入框是空的或没有；现在拒绝，框保持原样。
- **KI-397**：模型变化时没有内存来增减 `when`、`Repeat` 的节点，以前这次变化就丢了；现在下一次更新再试。

## 行为变化

- `lnv_node_clear` 会失败：控件拒绝新的值时返回错误，原来的值留着。
- `editable`、`filterable` 会返回 `LNV_ERR_OUT_OF_MEMORY`；输入框会超过树的最大深度时返回 `LNV_ERR_LIMIT_EXCEEDED`。
- `PropertyGrid` 的 `get_value` 在绘制时折叠分组或刷新，以前生效，现在返回错误。
- 图层用完、但外面没有别的圆角裁剪时，圆角照样是圆的，以前退成方角。
- `when`、`Repeat` 因为内存不足失败时，`on_eval_error` 只在第一次失败时调用；里面的节点自己的错误，每试一次说一次。
- 模型的 `get` 一直返回 `LNV_ERR_OUT_OF_MEMORY` 时，用到它的 `when`、`Repeat` 建不出布局实例，返回这个错误；以前当作“没有这个值”。没有这个值应当返回 `LNV_ERR_NOT_FOUND`。

公共接口没有增减，只改了注释里的 `@return`。

## 测试

新用例都先在旧代码上失败，只有 `ui.pro.combo_box_not_editable_oom` 例外：它防的是新代码出错，旧代码也能过。

逐处改坏的结果：

| 问题 | 改坏 | 能发现 |
|---|---|---|
| KI-2009 | 30 | 27 |
| KI-2019 | 19 | 16 |
| KI-2041 | 9 | 7 |
| KI-2017 | 1 | 1 |
| KI-2012 | 24 | 24 |
| KI-2021 | 5 | 5 |
| KI-399 | 25 | 20 |
| KI-397 | 16 | 14 |

KI-2017 主要靠和旧代码比对：表里 96 个函数，39 个在旧代码上直接失败；第 40 个用改坏确认。

没有发现的几处：

- 走不到的分支，或者去掉后结果一样：KI-2009 三处，KI-2019 三处，KI-2041 两处，KI-399 五处。
- KI-397 两处没有写用例：排在失败节点后面的新节点当次就做（不做也只晚一次更新）；先内存不足、再出别的错误时照样通知。

#464 审查的随机测试（在 Windows 上编译同一个程序）：修前重现了 500 段里的 2 段。修后 6 种设置各跑 1500 段，没有一段不稳定。

合并 `origin/main`（`f9e04256a`）之后跑的：

- Windows（MSVC）：完整构建通过。不开窗口的界面测试 583 个、`lnv_anim_tests` 21 个、`lnv_layout_runtime_tests` 80 个，0 失败。
- Windows：`golden.d3d11.ui_` 39 个、`golden.d3d11.r2d` 16 个，`render2d.d3d11`、`render2d.d3d12` 各 76 个，0 失败。
- Linux（WSL，clang，ASan+UBSan，设置同 CI）：同样的界面、动画、布局测试 0 失败；`render2d.vulkan` 76 个、`golden.vulkan.ui_` 39 个（软件渲染 lavapipe）0 失败。
- gcc `-O2` 对改过的模块和测试没有警告。`check_repo.py`、`known_issues.py check`、ABI 检查通过。

没有测：macOS、Android、iOS；Linux 的 TSan；会开窗口的测试（平台、应用、剪贴板、拖放、托盘、对话框）；`golden.d3d12`、`golden.gles3`。

## 没有修，已登记

- KI-2040：动画放完或取消以后，用 `lnv_anim_play`、`lnv_anim_seek` 重放，属性不跟着动。
- KI-2042：创建列表行时内存不足，那一行空着，到下次布局才补。
- KI-2043：`lnv_ui_set_reduced_transparency` 没有 KI-2017 的检查。修 KI-2017 时另有分支在改 `ui_effects.c`，所以没有动。
- KI-2044：`ComboBox` 下拉列表的圆角设置没有生效。改了会动 Golden 参考图。
- KI-2045：内存不足时 `PROPERTY_CHANGED` 事件会丢，没有报错（读代码，没有实测）。
- KI-2046：在 `filterable` 的输入框里打字时设 `editable`，再按 Esc，输入框变空。
- 独立审查时发现、以前就有的：KI-2047（行在布局途中改了排在前面的节点，要等下一次布局）、KI-2048（表格和树在自己的公共函数里被单元格销毁，用到已释放的内存）、KI-2049（动画和事件的三个小毛病）。

## 独立审查后改的

- KI-2009：`lnv_anim_seek` 跳回延迟段，延迟过完了属性仍是底值，直到动画的值变化（`ui.anim.seek_back_into_the_delay`）。
- KI-397：等着内存的 `when`、`Repeat` 多了，每次模型变化都全部重试（4000 个要 5 秒）；多于 4096 个时内存恢复后也不出现（`layout.runtime.many_wait_for_memory`）。
- KI-399：焦点处理函数在关掉 `filterable` 的途中又设 `editable`，没有输入框（`ui.pro.combo_box_editable_again_on_focus`）。
