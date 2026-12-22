# 2026-12-22 — `T5-WB-03` 工作台基础设施 PR 3（`ToolBar` + `StatusBar`）

- **分支**：`neon/T5-WB-03-toolbar-statusbar`（PR #429；基于 `01bc29d9f` 并合并 `origin/neon/T5-WB-01b-followups` `7c4276ffe`）
- **规范**：`RFC-0028` §3.1–§3.2、§9、§10、§11 PR 3
- **状态**：`in progress`（PR #429 第 086 轮审查修订完成，待复审与 CI）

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

- `tests/golden/ref/{vulkan,metal,gles3}/ui_workbench_chrome.png`：本机无软件 Vulkan（lavapipe）/Metal/GLES3 环境，禁止跨后端代用；需从对应 CI 真实制品核对后补入。
- Linux / macOS / Android 平台编译与运行、ASan / TSan / UBSan、共享库导出与 amalgamation 全量 CI 构建待推送后由 CI 验证。
- 真实屏幕阅读器（Narrator/NVDA）端到端语音交互未在本机人工验收。
