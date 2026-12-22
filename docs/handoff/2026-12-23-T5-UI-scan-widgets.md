# 2026-12-23 · T5-UI-scan-widgets：三个控件修复分支合成一个

- 分支：`claude/T5-UI-scan-widgets`，基于 `neon/T5-WB-01b-followups`（PR #428）
- 状态：`implemented (untested on Linux, macOS, Android)`；CI 还没有运行
- 合并了 `neon/T5-UI-scan-menu-scroll`、`neon/T5-UI-scan-tree-table`、`neon/T5-UI-scan-text-split`；各自改了什么，见同一天的三份 `T5-UI-scan-*` 交接

## 合并时改的

- **核心不再点名控件**。三个分支都在 `ui_draw.c`、`ui_events.c` 里加了对菜单、树、表格的直接调用。现在这些控件在注册时交一张 `LnvUiClassHooks_` 表（是否裁剪子节点、子节点区域、画在子节点上面的内容、光标），核心只看表。不用这些控件的程序以后可以不链接它们（`KI-268`，还没有完成）。
- **表格**：
  - 用键盘移到某一列时，列尾不再被竖滚动条盖住 8 DIP。
  - 从右往左排版时，首列从竖滚动条旁边开始；横滚动条的滑块和横向滚轮跟着内容的方向走。
- **属性面板**：数据源在读屏软件查询某一行时重新加载，那一行返回 `LNV_ERR_NOT_FOUND`；以前返回的名字指向已释放的内存。
- 长菜单的箭头改用 `lnv_ui_icon_draw_`，应用注册的图标包也对它生效。

新测试 `ui.pro.scan_table_scrollbars_and_columns` 和 `ui.pro.scan_property_grid_reload_in_semantics` 在改动前失败。

## 测试

Windows，MSVC Debug：界面测试按组运行，全部通过；C++ 单元构建和单文件构建编译通过；`check_repo.py` 通过。

没有测试：Linux、macOS、Android，ASan，真实的读屏软件，触摸拖动滚动条。

## 留下的事

- 读屏软件看到的树和表格角色（扫描报告的 N5）没有改。
- `ScrollView` 动画滚动结束时不发 `onScroll`。
