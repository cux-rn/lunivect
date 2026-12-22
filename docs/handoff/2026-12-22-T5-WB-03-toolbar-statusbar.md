# 2026-12-22 — `T5-WB-03` 工作台基础设施 PR 3（`ToolBar` + `StatusBar`）

- **分支**：`neon/T5-WB-03-toolbar-statusbar`（PR #429；基于 `01bc29d9f` 并合并 `origin/neon/T5-WB-01b-followups` `7c4276ffe`）
- **规范**：`RFC-0028` §3.1–§3.2、§9、§10、§11 PR 3
- **状态**：`in progress`（PR #429 第 087 轮审查修订完成，待复审与 CI）

## 审查修订对照（PR #429）

### 阻塞项（B1–B11，均先补失败回归并验证失败）

| 编号 | 修复内容 | 验证测试 |
| :--- | :--- | :--- |
| B1 | `ui_events.c` + `ui_internal.h` 增加子项提示文字与锚点矩形内部接口；`ToolBar`/`StatusBar` 实现 `tooltip`（含 `"标签 (Ctrl+S)"` 与覆盖文字）并填入语义 `description` | `ui.workbench.rv429_tooltips_and_mnemonics` |
| B2 | 实现 `hide_in_overflow = false` 移入溢出弹层、关闭时移回工具栏；仅含隐藏自定义项溢出时不显示死 `…` 按钮 | `ui.workbench.rv429_overflow_custom_and_placement` |
| B3 | 溢出菜单定位：横向 `LNV_POPUP_BELOW` 纵向偏移为 0；竖向 `LNV_POPUP_END` 取按钮 `y`；RTL 镜像对齐 | `ui.workbench.rv429_overflow_custom_and_placement` |
| B4 | `ToolBar` 与 `StatusBar` 按下时仅接受 `LNV_BUTTON_LEFT`，右键/中键不执行命令 | `ui.workbench.rv429_mouse_buttons_keys_and_cancel` |
| B5 | `ToolBar` `KEY_DOWN` 仅当 `event->target` 为工具栏本身时处理，子控件 `CheckBox`/`Slider` 上按 `Enter`/`Space`/`End` 不误触按钮命令 | `ui.workbench.rv429_mouse_buttons_keys_and_cancel` |
| B6 | 作用域外命令借用同名命令的标签与图标（保持 `enabled = false`），无图标命令始终显示文字（不画假 `"settings"` 齿轮）；溢出菜单按打开前作用域解析；焦点变化时重测 | `ui.workbench.rv429_scope_fallback_and_resize` |
| B7 | `set_items`/`set_sections` 提交前检查祖先关系与子树深度，失败原子回滚并返回错误，杜绝 `heap-use-after-free` 与节点泄漏 | `ui.workbench.rv429_custom_node_attach_and_reparent` |
| B8 | 实现 `semantic_focused_sub_id` 与 `semantic_hit_test_sub_id`（`ToolBar`/`StatusBar`），方向键/`Home`/`End` 发出正确 `sub_id` 焦点事件 | `ui.workbench.rv429_semantics_focus_and_hittest` |
| B9 | `StatusBar` 最后一个可见分区永不隐藏，宽度钳制到 `avail_w` 并省略号截断；同步补充 `docs/rfc/0028-desktop-workbench-infrastructure.md` §3 一句规则 | `ui.workbench.rv429_statusbar_collapse_and_misc` |
| B10 | `widget_common.{h,c}` 新增共用 `lnv_w_strip_mnemonic_`（`&x → x`、`&& → &`），两个控件显示、语义名称与溢出菜单统一调用 | `ui.workbench.rv429_tooltips_and_mnemonics` |
| B11 | 补全 20 项变异回归断言、Windows UIA 客户端测试（`a11y.win32.workbench_toolbar_statusbar`）与 `ui_workbench_chrome` Golden 场景（已核对提交 D3D11/D3D12 真实参考图） | 见下表 |

### 非阻塞项（NB1–NB21）

- **NB1**：二次点击 `…` 关闭菜单不再重开。
- **NB2**：无图标命令在只图标模式下回落显示文字（随 B6 解决，并由 `rv429_visual_pixels_and_no_icon` 校验）。
- **NB3**：从本工具栏子控件或另一条工具栏 `Shift+Tab`/`Tab` 进入时沿用 `previous_focus`。
- **NB4**：`ui_events.c` `keep_focus` 向上遍历非可聚焦子控件至所属 `ToolBar`/`StatusBar`。
- **NB5**：`custom_node` 被应用移走后，`set_items`/`set_sections` 不再误销毁。
- **NB6**：处理 `POINTER_CANCEL`，取消后不误触发。
- **NB7**：按 `cmd_version` 与作用域缓存命令解析结果（实测 4000 命令 30 按钮：`ui_draw` Debug **`0.0427 ms/frame`**，Release **`0.0193 ms/frame`**，`< 0.2 ms`）。
- **NB8**：`ui_internal.h`/`ui_events.c` 新增不占应用 64 槽位的 `internal_cmd_listeners`。
- **NB9**：`src/app/a11y_win32.cpp` 为带 `CHECKED | MIXED` 状态的 `LNV_ROLE_BUTTON` 提供 `UIA_TogglePatternId`（由 `a11y.win32.workbench_toolbar_statusbar` 验证）。
- **NB10**：隐藏的 `live_region` 分区改文字时不播报。
- **NB11**：文字超出 `max_width_dip` 使用省略号截断。
- **NB12**：不确定进度条动画绘制。
- **NB13**：`set_text`/`set_progress`/`set_visible` 值不变时不标脏；仅数值变化只标 `RENDER | SEMANTICS`。
- **NB14**：当前焦点按钮变为禁用后按方向键移向下一个可用按钮而非跳回首项。
- **NB15**：不吞掉带修饰键的全局快捷键（如 `Alt+Left`）。
- **NB16**：空工具栏不再占 Tab 停靠点。
- **NB17**：工具栏尺寸变化/折叠时关闭溢出菜单。
- **NB18**：极窄宽度保护 `…` 边界，自定义输入框留出上下内边距。
- **NB19**：`set_sections` 非法 UTF-8 统一返回 `LNV_ERR_INVALID_ARGUMENT`。
- **NB20**：移除 `tests/ui/test_workbench_p3.c` 硬编码本地构建路径，默认不写文件，改由 `LNV_WB03_SHOT_DIR` 控制。
- **NB21**：同步更新 `TASKS.md` 与本交接文档。

## 本机验证结果（Windows Clang 21.1.0）

- **修改前失败回归**：8 个新增 `ui.workbench.rv429_*` 用例在未修改代码上实测 `8 tests, 8 failed`。
- **UI 全量测试**：`lnv_ui_tests.exe`（Debug）**`249 tests, 0 failed`**（含 `ui.workbench.` 35 项）。
- **Windows UIA 实测**：`lnv_a11y_win32_tests.exe --filter a11y.win32.workbench_toolbar_statusbar` **`1 tests, 0 failed`**（验证 `ToolBar`/`StatusBar`/`Button`/`ProgressBar`、`InvokePattern`、`TogglePattern`、`RangeValuePattern`、`LiveSetting` Off/Polite 与去助记符名称）。
- **Golden 参考图**：`golden.d3d11.ui_workbench_chrome` 与 `golden.d3d12.ui_workbench_chrome` 已生成并用图像查看器逐张核对（浅色 360×120，全部内置矢量图标清晰无占位框，勾选态蓝底蓝框、禁用项灰化、分隔线、`…` 溢出、`Ready`/`UTF-8`/60% 进度条/`Sync` 均无裁切）。
- **变异测试（对应 `rv429` 全部 20 处）**：**`20/20` 捕获、`0` 存活**（19 处由本地变异脚本一次捕获，第 20 处 `previous_focus` 修正脚本零句柄写法后独立复跑被 `toolbar_focus_scope_and_commands` 与 `rv429_scope_fallback_and_resize` 捕获）。
- **4000 命令性能基准（NB7，`ui.workbench.rv429_perf_4000_cmds`）**：
  - Release：`ui_draw = 0.0193 ms/frame`（含 WARP 软渲染提交 `0.9931 ms/frame`），通过 `< 0.2 ms` 断言。
  - Debug：`ui_draw = 0.0427 ms/frame`（含 WARP 软渲染提交 `1.0131 ms/frame`）。
- **C++17 / 单文件兼容**：`lnv_header_cpp` 与 `lnv_all_cpp_unity` 编译通过（`src/` 无复合字面量）。
- **静态检查**：
  - `tools/checks/check_abi.py --check`：`ABI check passed: 719 baseline functions, 1071 baseline constants, 350 experimental types (0 back-references).`（exit 0）。
  - `tools/checks/check_repo.py`（带 `LNV_DXC`、`LNV_SPIRV_CROSS`）：`Repository checks passed.`（exit 0）。

## 未在本机验证 / 待 CI 产出

- `tests/golden/ref/{vulkan,metal,gles3}/ui_workbench_chrome.png`：Metal/GLES3 在当前 Windows 主机上无对应环境（禁止跨后端代用）；WSL `Lunivect-CI` 具备软件 Vulkan（lavapipe），Vulkan 参考图待从 CI 真实制品核对后补入。
- Linux / macOS / Android 平台编译与运行、ASan / TSan / UBSan、共享库导出与 amalgamation 全量 CI 构建待推送后由 CI 验证。
- 真实屏幕阅读器（Narrator/NVDA）端到端语音交互未在本机人工验收。

## 第 087 轮二次审查修订（`rv429b`，针对 `e59b492b0`）

所有修改项均遵循“先写失败测试并确认修复前失败 → 最小修复 → 验证通过 → 独立提交推送”。

### 阻塞问题（B1–B4，全部修复）

| 编号 | 提交 | 修复内容 | 修复前失败 → 修复后通过 |
| :--- | :--- | :--- | :--- |
| B1 | `164cde494`, `1e844cb21` | `LnvWtbItem_` 新增 `has_saved_nat` / `saved_nat_main` / `saved_nat_cross`，将溢出宽度计算与自定义节点当前挂载位置彻底解耦；仅在用户关闭或按保存宽度重算后溢出集为空时关闭菜单 | `ui.workbench.rv429b_overflow_custom_stays_open`：修复前 22 项检查失败 → 修复后 `1 tests, 0 failed` |
| B2 | `f234f93fc` | `lnv_tool_bar_set_items` / `lnv_status_bar_set_sections` 先将 `st->items` / `st->sections` 切换到 `staging` 并复位悬停/按下/焦点，再释放旧数组（防止 `FOCUS_LOST` 回调重入读写已释放内存），并重取节点指针检查存活 | `ui.workbench.rv429b_set_items_focus_lost_reentrancy`（2 控件 × 4 种重入动作）：修复前 Windows 报 `tracking allocator: pointer not owned by this allocator` 崩溃 → 修复后 Windows 与 Linux ASan+UBSan 均通过 |
| B3 | `1a28066b5` | `widget_tool_bar.c` 纯文本/无图标与图标在上分支设 `tp.align = 3u`（`LNV_TEXT_ALIGN_LEFT`），避免 RTL 下文字右偏被裁切 | `ui.workbench.rv429b_rtl_text_not_clipped`：修复前 `fabsf(left_m - right_m) <= 4.0f` 与 `right_m >= 2.0f` 失败（9 项）→ 修复后 `1 tests, 0 failed`；并新增 `ui_workbench_chrome_rtl` Golden |
| B4 | `1a28066b5` | `lnv_w_strip_mnemonic_` 仅在文本来自 `ci.label` 时调用；StatusBar 普通文字、进度文字、未找到命令回退与全部 `tooltip_utf8` 原样保留 `&`；同步修正旧用例 `rv429_tooltips_and_mnemonics` 对普通 StatusBar 文本 `"&Ready"` 的期望 | `ui.workbench.rv429b_plain_ampersand_preserved`：修复前 7 项失败（`Open the R&D folder` / `AT&T tool` / `Saved C:/R&D/AT&T.txt` / `Save A&B` / `Sync R&D` / `Saved C:/Tom & Jerry/x`）→ 修复后 `1 tests, 0 failed` |

### 非阻塞问题与测试缺口（已按要求完成二.1–5、7、9、11、13 + `sb:126` + 3 组 Golden）

| 编号 | 提交 | 修复内容 | 修复前失败 → 修复后通过 |
| :--- | :--- | :--- | :--- |
| 二.1 | `0013ed0de` | `ui_keymap.c` `km_notify_all_named_` 与 `km_notify_changed_overrides_` 同时检查 `internal_cmd_listeners.count` | `rv429b_nb1_keymap_updates_tooltip`：修复前 `strstr(tt, "Ctrl+K") != NULL` 失败 → 修复后通过 |
| 二.2 | `0013ed0de` | `LnvWtbItem_.cached_label` 扩至 `LNV_UI_MAX_COMMAND_STR_BYTES + 1u`（257）、`cached_icon` 扩至 `LNV_UI_MAX_ICON_NAME_BYTES + 1u`（129）；`lnv_w_strip_mnemonic_` 改为按 UTF-8 码点边界安全截断并附省略号 | `rv429b_nb2_long_label_and_icon`：修复前 `strlen == 240u` 与 `strcmp` 失败 → 修复后通过 |
| 二.3 | `0013ed0de` | `LnvUi` 记录 `tooltip_suppressed_node` / `tooltip_suppressed_sub`；按下后抑制同一项/子项重arm，移至不同项/子项或离开窗口时清除 | `rv429b_nb3_click_suppresses_tooltip_rearm`：修复前 `rv_active_tooltip_text_ == NULL` 失败 → 修复后通过 |
| 二.4 | `0013ed0de` | `widget_status_bar.c` 新增 `lnv_wstb_is_effectively_visible_`，在 `arrange` 与 `TIMER` 中检查视口/包围盒/祖先可见性与挂载状态，并接入 `property_changed`（`LNV_PROP_VISIBILITY`）重arm | `rv429b_nb4_sb_hidden_no_anim_wake`（HIDDEN/COLLAPSED/detached/0×0）：修复前 `wakes == 0u (13 vs 0)` ×4 失败 → 修复后清零通过 |
| 二.5 | `0013ed0de` | `ui_popup.c` 新增 `lnv_uipop_close_hidden_anchors_` 并在 `lnv_ui_update` step 4b（`reconcile` 后）关闭锚点不可见的 `ToolBar` 溢出菜单 | `rv429b_nb5_hidden_toolbar_closes_overflow`：修复前 `popups.count == 0u (1 vs 0)` 失败 → 修复后通过 |
| 二.7 | `0013ed0de` | `lnv_wtlb_return_overflow_customs_` 用 `lnv_node_insert_before` 插在后续仍在工具栏上的自定义节点之前，保持 Tab 顺序 | `rv429b_nb7_overflow_return_preserves_tab_order`：修复前 `first_child == s1` 与 `next_sibling == s2` 失败 → 修复后通过 |
| 二.9 | `0013ed0de` | `lnv_w_tool_bar_has_focus_stop_` 要求至少存在一个启用命令（或 `has_overflow`），并沿用 `FOCUS_GAINED` 的 `previous_focus` 继承规则以兼容从子控件/相邻工具栏进入 | `rv429b_nb9_all_disabled_toolbar_not_tab_stop`：修复前焦点落在全禁用 ToolBar 上 → 修复后跳过到 `b2` 通过；`rv429_scope_fallback_and_resize` 亦通过 |
| 二.11 | `0013ed0de` | `widget_status_bar.c` 进度条轨道宽度钳制至 `fminf(LNV_WSB_PROG_W, fmaxf(0.0f, r.w - LNV_WSB_PAD_X * 2.0f))` | `rv429b_nb11_narrow_progress_clamped`：修复前 `spill_px == 0u (302 vs 0)` 失败 → 修复后通过 |
| 二.13 | `0013ed0de` | `lnv_wtlb_init_` / `lnv_wstb_init_` 向上传播 `lnv_uiev_add_internal_cmd_listener_` 的错误码 | `rv429b_nb13_init_listener_oom_propagates`：修复前双控件均静默丢监听返回 OK → 修复后通过 |
| `sb:126` | `1a28066b5` | 补充应用移走自定义节点后 `set_sections(NULL, 0)` 与销毁状态栏不误销毁节点的回归 | `rv429b_sb_reparented_custom_survives`：通过 |
| Golden | `1af177f91` | 新增 `ui_workbench_chrome_dark`、`ui_workbench_chrome_150`（540×180）、`ui_workbench_chrome_rtl`（文本按钮验证 B3），仅提交真实生成并逐张目视核对的 D3D11/D3D12 PNG | `golden.d3d11.ui_workbench_chrome*` **`4 tests, 0 failed`**（`0 px > 2/255`）；`golden.d3d12.ui_workbench_chrome*` **`4 tests, 0 failed`**（`0 px > 2/255`） |

> 未改动项（按指示留待后续/他处处理）：二.6（未勾选开关按钮 Toggle）、二.8（其他弹层保留作用域）、二.10（命令名索引）、二.12（`"More toolbar items"` i18n）、二.14（`ui_events.c` 直接调用/链接体积）、二.15（全局 RTL 提示框定位）。

### 第 087 轮验证结果

- **Windows Clang 21.1.0（Debug）**：
  - `lnv_ui_tests.exe`：**`263 tests, 0 failed`**（含 `ui.workbench.*` 49 项，4000 命令基准 `ui_draw=0.0564 ms/frame`）
  - `lnv_golden_tests.exe`（`d3d11`/`d3d12` `ui_workbench_chrome*`）：共 8 项全部通过，新增 6 张 PNG 均已人工目视检查（无裁切、Dark 对比清晰、150% 锐利、RTL 右端字符完整）
  - `lnv_header_cpp`、`lnv_all_cpp_unity`：编译通过
- **WSL `Lunivect-CI` Clang 18.1.3 ASan+UBSan（`LNV_ENABLE_APP=OFF`, `detect_leaks=0:abort_on_error=1`）**：
  - `lnv_ui_tests --filter ui.workbench.`：**`49 tests, 0 failed`**（无 ASan/UBSan 报告；依赖 D3D11 的 4 个像素/性能子测试按预期在 Linux 打印不支持并跳过）
- **静态检查**：
  - `tools/checks/check_abi.py --check`：`ABI check passed: 719 baseline functions, 1071 baseline constants, 350 experimental types (0 back-references).`（exit 0）
  - `tools/checks/check_repo.py`（带 `LNV_DXC`、`LNV_SPIRV_CROSS`）：`Repository checks passed.`（exit 0）
- **未在本机验证**：
  - `tests/golden/ref/{vulkan,metal,gles3}/ui_workbench_chrome{,_dark,_150,_rtl}.png` 需从对应 CI 制品核对后补入（禁止跨后端代用）。
  - 本轮未重跑会创建真实窗口的 `lnv_a11y_win32_tests`。
  - Linux/macOS/Android 全量 CI 与真实读屏软件交互待 CI/人工验证。

## 第四轮审查之后（2026-12-23，Claude）

- **去掉了“溢出的项目变化时重建打开着的菜单”。** 重建会让菜单里的搜索框丢掉焦点和正在组的字，接着按回车会执行一个命令；用键盘选中的菜单项也会跳回第一个。它解决的只是同一个命令暂时在两边都出现，两边都能用。现在菜单打开后内容不变，没有东西溢出时才关闭。
  - 测试 `ui.workbench.overflow_menu_keeps_the_focus`：窗口变窄、变宽、命令标签变长时继续打字，再按回车。
- **关闭后的菜单不再越积越多。** 句柄保留到下次打开时销毁。不能在关闭事件里直接销毁：选中项的命令在它之后才执行。
  - 测试 `ui.workbench.overflow_menus_do_not_pile_up`：打开、关闭 30 次，分配数不增长。
- **更新工具栏、状态栏时保留得住自己的控件。** 应用先取下搜索框，再把它放进新的项目传回去，以前返回 OK，搜索框却被销毁。
  - 测试 `ui.workbench.new_items_keep_a_custom_node`：搜索框在栏里、在打开的菜单里、菜单关上以后，以及在状态栏里。
- 三条测试在旧代码上都失败。macOS 和真实输入法没有测。
