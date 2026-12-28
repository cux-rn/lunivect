# 交接：T5-WB-06 · 文档标签（RFC-0028 §8）与 `TabView` 6 处老问题

- **日期**：2026-12-28
- **分支**：`neon/T5-WB-06-document-tabs`（合并 `origin/claude/T5-WB-06-rfc` 的 RFC-0028 §8.4）
- **作者**：Neon
- **状态**：`implemented (untested on Android, iOS)`

## 1. 做了什么

### 1.1 6 处 `TabView` 老问题（均先写失败用例再修复，并已更新各自 `docs/known-issues/KI-*.md`）
- **KI-2130**：前面插入页时保持正在查看的页，更新 `selectedIndex` 并发一次 `onTabChange`；尚未布局/查看过任何页时（如 `.lnvl` 初始化）保持声明的 `selectedIndex`。换页 `onFocusLost` 回调中插入页也只显示目标页。已写进 `CHANGELOG.md`。
- **KI-2131**：销毁当前查看的页后实际看到的页换了，始终发一次 `onTabChange`（下标未变时 `old_index == new_index`），并在 `include/lunivect/ui.h` 注明。
- **KI-2136**：按住关闭按钮期间增删页不再错关相邻页，改为记录目标页句柄；`DockSpace` 同样按槽位稳定标识校验。
- **KI-2137**：禁用当前页时保持行为不变，在头文件与控件指南写明 `selectedIndex` 与可见回退页的关系；修复禁用/启用时标记布局脏以便刷新可见页。
- **KI-2135**：选中滚出视口的标签时通过既有 `lnv_wtab_drag_show_` 滚入；仅在实际选中页变化时触发，不打断用户拖动或箭头滚动。
- **KI-2141**：溢出的 `TabView` 标签条接入 `lnv_uitouch_owner_`，与拖放复用滚动范围，越界停在边界不回弹。
  - 原用例 `ui.reorder.tabs_touch_reorder` 此前按未滚动宽度假设手指拖动行为，新增滚动范围后同步明确容器宽度条件并补 `ui.touch.tab_bar_scroll`。

### 1.2 文档标签（RFC-0028 §8.1–8.4）
- **单一视觉次序来源**：`TabView`、`DockSpace` 与 `ui_reorder.c` 统一走视觉次序映射函数（固定标签在前、其余在后，各自保持原有顺序；拖动排序限制在各自组内）。
- **属性与公开接口**：
  - `TabView` 附加属性 `TabView.dirty`（184）、`TabView.pinned`（185），以及通用枚举属性 `tabSwitchMode`（186：`linear` / `mru`），同步更新 `metadata/widgets/{TabView,DockSpace}.json`、`ui_registry.c` 与生成表。
  - `LnvDockPanelDesc` 尾部新增 `pinned`、`dirty`（通过 `LNV_DESC_HAS` 向后兼容旧 `size`，缺省取自 `lnv_dock_panel_desc_default()`）；新增 `lnv_dock_space_set_panel_pinned`、`lnv_dock_space_is_panel_pinned`、`lnv_dock_space_set_panel_dirty`、`lnv_dock_space_is_panel_dirty`。
  - 固定标签不显示关闭钮、不响应关闭热键或中键（且不吞按键，交由上层处理）。
- **视觉与无障碍**：新增 `"pin"` 矢量图标；未保存圆点预留固定宽度，悬浮/聚焦/按下时切换为 `×`；高对比度主题配对配色；新增两条内置字符串 `LNV_UI_STR_TAB_MODIFIED`（21）、`LNV_UI_STR_TAB_PINNED`（22）与共用 `lnv_w_tab_sem_desc_`。
- **布局 JSON 与 Fuzz**：`DockSpace` JSON 新增可选 `"pinned"` 面板 ID 数组，严格校验类型与重复项，失败原子回滚；`tests/fuzz/corpus/dock_layout/` 新增 3 个种子（`14_pinned_tabs.json`、`15_pinned_bad_dup.json`、`16_pinned_wrong_type.json`）。
- **共用 MRU `Ctrl+Tab` 切换器**：实现于 `src/ui/ui_tab_switch.c`，`TabView`（默认 `linear`）与 `DockSpace`（默认 `mru`）各提供回调表；`ui_events.c` 无会话时仅多一次指针判断；处理悬浮面板跨窗口切换、`Ctrl` 释放丢失、失焦取消及会话中删页/隐藏/重入/销毁 `LnvUi`。
- **Gallery `"Workbench"` 页**：仅用公开接口搭建（`MenuBar` + `LnvMenuModel`、`ToolBar`、含固定/未保存/分栏的 `DockSpace`、`StatusBar`），并更新 26 张 D3D11 与 26 张 Vulkan Gallery 参考图。
- **文档与参考图**：新增 `ui_doc_tabs` 参考图（五后端测试入口，已生成并目视复核 D3D11、D3D12、Vulkan、GLES3；Metal 待 macOS 取回）；更新 API 参考、控件指南、功能矩阵、Qt 对照表、`TASKS.md` 与 `CHANGELOG.md`。

## 2. 体积结果（MSVC `/O2` `.text`，对比基线 `origin/main`）

| 阶段 | `widget_tab_view.c.obj` | `widget_dock_space.c.obj` | `ui_tab_switch.c.obj` | 较基线净增 | 预算 |
|---|---:|---:|---:|---:|---:|
| 基线 (`origin/main`) | `19,089 B` | `49,107 B` | — | `0 B` | — |
| 6 处老问题后 | `19,965 B` | `49,107 B` | — | **`+876 B` (`+0.86 KB`)** | ≤ `2 KB` |
| 最终提交（含 MRU 切换器） | `22,531 B` | `51,933 B` | `7,670 B` | **`+13,938 B` (`+13.61 KB`)** | ≤ `15 KB` |

## 3. 验证记录

- **Windows MSVC Debug**：
  - `lnv_ui_tests ui.tabs. ui.doc_tabs. ui.reorder. ui.touch. ui.scroll. ui.zoom. ui.widgets.overlays. ui.pro.dock`：375/375 通过（含 500 轮随机差分模型 `tab_view_randomized_oracle` 与 OOM 扫描 `oom_sweep`）
  - `lnv_ui_tests ui.binding. ui.layout. ui.semantics. ui.focus ui.a11y. ui.workbench.`：218/218 通过
  - `LNV_TEST_DERIVED=1 lnv_ui_tests ui.doc_tabs.`：10/10 通过
  - `lnv_layout_runtime_tests`：119/119 通过（含 `layout.runtime.doc_tabs_lnvl_and_hot_reload`）
  - `lnv_layout_sema_tests`：33/33 通过
  - `lnv_fuzz_dock_layout_replay`：回放 16 个输入通过
  - `lnv_gallery_tests`：`app.gallery.workbench_page`、`app.gallery.header_nav_and_accent_polish`、`app.gallery.pro_widgets_rtl_text_alignment`、`app.gallery.golden.d3d11`（26/26，0 像素差）均通过；`lunivect-gallery --software --page workbench --frames 3` 退出码 0
  - `lnv_golden_tests`：`golden.d3d11.ui_doc_tabs`（0 像素差）、`golden.d3d12.ui_doc_tabs`（0 像素差）
  - `lnv_header_cpp`：C++17 头文件编译通过
- **Windows MSVC Release**：`lnv_ui_tests ui.tabs. ui.doc_tabs. ui.pro.dock` 46/46 通过。
- **Linux Clang ASan+UBSan+LSan**：
  - `ui.tabs. ui.doc_tabs. ui.reorder.tabs ui.pro.dock`（67/67）、`LNV_TEST_DERIVED=1 ui.tabs. ui.doc_tabs. ui.reorder.tabs`（46/46）、`layout.runtime.doc_tabs_lnvl_and_hot_reload`（1/1）、`lnv_layout_sema_tests`（32/32，1 项 locale 跳过）、`lnv_fuzz_dock_layout_replay`（16 输入）、`lnv_gallery_tests app.gallery.workbench_page app.gallery.header_nav_and_accent_polish`（2/2）与 `golden.gles3.ui_doc_tabs`（`xvfb-run` + `LNV_TEST_GLES3_REQUIRED=1`，0 像素差）在 `detect_leaks=1` 下全部 0 失败、0 泄漏；
  - 含软件 Vulkan GPU 测试的整组（`ui.tabs.`..`ui.pro.dock` 375/375、`ui.binding.`..`ui.workbench.` 218/218、`lnv_layout_runtime_tests` 119/119、`app.gallery.golden.vulkan` 26/26 0 像素差、`golden.vulkan.ui_doc_tabs` 0 像素差）业务断言 0 失败，仅在退出时见 Mesa lavapipe 驱动线程 `<unknown module>` 的 LSan 报告（无 Lunivect 帧）。
- **Linux GCC 13.3.0 Release**：`lnv_ui_tests` 75/75、`lnv_layout_runtime_tests` 119/119、`lnv_layout_sema_tests` 32/32、`lnv_fuzz_dock_layout_replay` 16 输入全部通过。
- **编译器与仓库静态检查**：`clang-cl` 严格标志全量改动 `.c` 清洁、`gccsyn.sh` `rc=0`、`gccamal.sh` `rc=0`、`clangamal.sh`（`render2d`/`full` × C17/C++17 四项 `rc=0`）、`check_repo.py`、`check_abi.py --check`、`known_issues.py check --no-table`、`check_registered_tests.py`、`tools/metagen/test_metagen.py` 全部通过。

## 4. 未测与待收尾项

- 未在 Android、iOS 上测试。macOS（run 52191197257，Debug 和 Release）除了缺参考图的几项以外全部通过。
- Metal 参考图已从那次运行取回：`ui_doc_tabs`、`gallery_workbench_100` 和侧边栏变了的 25 张。新的两张和 D3D11 的相比每个像素最多差 2/255。
- 未跑 `ui.drag`（会触发系统拖放）。

## 5. 审查时改的（Claude，2026-12-28）

审查读了全部源码的改动，另写了一个随机程序去弄坏它：`TabView` 和 `DockSpace` 放在一起，随机增删、移动、固定、禁用、切换、点击、存取布局，应用的回调里再随机做同样的事（最多套 3 层），一部分分配随机失败。最后的代码上，Windows Release 6 000 轮、ASan 5 000 轮，没有出错。查出并改了：

1. **标签多了以后每帧都慢**：排版和画每个标签都要把所有页的 `pinned` 重新问一遍，时间随标签数的平方涨。1 000 个标签排一次版 34 ms，现在 0.18 ms；100 个从 0.4 ms 到 0.03 ms。排版时把看到的次序记进各个标签，`MEASURE` 干净时直接用；次序变了就一定要重新排版，这时照旧现算。随机程序每一步都拿它和现算的比。
2. **读屏提示写死了英文**：`Ctrl+Tab` 念的 “2 of 4” 不能翻译。新增内置文字 `LNV_UI_STR_TAB_POSITION`（23，`"{0} of {1}"`），和拖动换位置的提示用同一段代码填数字。
3. **长标题时不念**：标题在第 300 个字节处截断，正好落在一个汉字中间时整句都被拒绝。现在截在两个字之间。没有标题的页只念位置。用例 `ui.doc_tabs.switcher_announcement`。
4. `lnv_node_destroy` 里新加的一行缩进错了，还占了上一行的注释；`ui_internal.h` 里一条注释留在了别的段落上。

体积在改完以后是 `widget_tab_view.c` 23,215 B、`ui_tab_switch.c` 7,643 B，合计比基线多 14.25 KB（上限 15 KB）。Gallery 的 “Workbench” 页补了参考图 `gallery_workbench_100`。写那一页时记下的 5 处别扭，定了怎么办，写在 RFC-0028 §8.5，下一批做。

登记了 KI-2240（读屏的说明用一块公用的缓冲，以前 `ComboBox`、`PropertyGrid` 也这样）。
