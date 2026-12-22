# 2026-12-22 — `T5-WB-03` 工作台基础设施 PR 3（`ToolBar` + `StatusBar`）

- **分支**：`neon/T5-WB-03-toolbar-statusbar`（基于 `neon/T5-WB-01-cmd-icons-keymap` `2ae0b885a`，**本地开发中，尚未开 PR**）
- **规范**：`RFC-0028` §3.1–§3.2、§9、§10、§11 PR 3
- **状态**：`in progress`（本地开发与自测）

## RFC-0028 要求与测试一一对应清单

| 编号 | RFC-0028 要求 | 对应测试（`tests/ui/test_workbench_p3.c`） |
| :--- | :--- | :--- |
| TB-01 | `LNV_TOOLBAR_MAX_ITEMS = 128u`，超限返回 `LNV_ERR_LIMIT_EXCEEDED` | `ui.workbench.toolbar_validation_and_atomicity` |
| TB-02 | `flags`/`reserved0`/`reserved1` 非 0、重复/已挂载 `custom_node`、非法 `command_name`/UTF-8/控制字符被拒绝，且失败时不改现有项、`custom_node` 仍归调用方 | `ui.workbench.toolbar_validation_and_atomicity` |
| TB-03 | `LnvToolBarItemKind` 支持 `COMMAND` / `SEPARATOR` / `SPACER` / `CUSTOM` | `ui.workbench.toolbar_modes_and_custom_items` |
| TB-04 | 4 种显示模式：`iconOnly` / `textOnly` / `iconTextBeside` / `iconTextBelow`；`orientation` 支持 `horizontal`/`vertical`；`iconSize` 夹到 `[12, 48]` | `ui.workbench.toolbar_modes_and_custom_items` |
| TB-05 | 鼠标点击工具栏按钮**绝不夺走键盘焦点**，命令始终按当前焦点作用域解析与执行 | `ui.workbench.toolbar_focus_scope_and_commands` |
| TB-06 | `Tab` 进入工具栏期间按 `previous_focus` 解析启用/勾选/快捷键与执行目标（`previous_focus` 销毁后回落全局 `{0}`） | `ui.workbench.toolbar_focus_scope_and_commands` |
| TB-07 | 禁用、勾选（含单选组）、标签、图标与快捷键跟随命令监听实时同步刷新 | `ui.workbench.toolbar_focus_scope_and_commands` |
| TB-08 | 窗口变窄且 `overflowEnabled=true` 时放不下的按钮收进 `>>` 溢出菜单；真实点击/键盘打开菜单并执行溢出命令 | `ui.workbench.toolbar_overflow_and_keyboard` |
| TB-09 | 溢出 `CUSTOM` 项遵循 `hide_in_overflow` | `ui.workbench.toolbar_overflow_and_keyboard` |
| TB-10 | 键盘 roving tabindex：`Left`/`Right`（垂直 `Up`/`Down`）、`Home`/`End` 移动焦点，`Enter`/`Space` 激活，跳过分隔符/禁用项 | `ui.workbench.toolbar_overflow_and_keyboard` |
| TB-11 | RTL 下布局方向与 `Left`/`Right` 键位镜像，溢出按钮置于起始端（左侧） | `ui.workbench.toolbar_rtl_hc_and_semantics` |
| TB-12 | 高对比度主题下正常渲染（聚焦环、边框、文字对比度） | `ui.workbench.toolbar_rtl_hc_and_semantics` |
| TB-13 | 统一使用 `lnv_ui_icon_draw_` 与自定义矢量/位图图标（首帧 `mark_needed`） | `ui.workbench.toolbar_modes_and_custom_items` |
| TB-14 | 无障碍语义角色 `LNV_ROLE_TOOL_BAR = 39u`（UIA `UIA_ToolBarControlTypeId`），子项暴露名称、禁用/勾选/焦点状态及 `CLICK`/`FOCUS` 动作 | `ui.workbench.toolbar_rtl_hc_and_semantics` |
| SB-01 | `LNV_STATUS_BAR_MAX_SECTIONS = 32u`、`TEXT <= 512B`、`ID <= 64B`，超限/重复 `section_id`/NaN/Inf/非 0 `flags`/`reserved` 原子拒绝 | `ui.workbench.statusbar_validation_and_updates` |
| SB-02 | 4 种分区：`TEXT` / `COMMAND` / `PROGRESS` / `CUSTOM` | `ui.workbench.statusbar_validation_and_updates` |
| SB-03 | `set_text` / `set_progress`（拒绝 NaN/Inf、有限值夹 `[0,1]`）/ `set_visible` 就地更新 | `ui.workbench.statusbar_validation_and_updates` |
| SB-04 | 真实鼠标点击 `COMMAND` 分区不夺焦并按当前焦点作用域执行命令；禁用/标签跟随命令更新 | `ui.workbench.statusbar_layout_rtl_and_commands` |
| SB-05 | 总宽不足时按 `priority` 从低到高依次隐藏分区；`START`/`END` 对齐与 `flex` 拉伸，RTL 自动镜像 | `ui.workbench.statusbar_layout_rtl_and_commands` |
| SB-06 | 默认高度 `24.0` DIP，高对比度主题渲染正常 | `ui.workbench.statusbar_semantics_and_live_region` |
| SB-07 | 无障碍角色 `LNV_ROLE_STATUS_BAR = 40u`（UIA `UIA_StatusBarControlTypeId`）；**默认关闭播报**（`live_region == false` 不发 `announce`），仅 `live_region == true` 的分区在文本变更时发 `LNV_LIVE_POLITE` | `ui.workbench.statusbar_semantics_and_live_region` |
| VIS-01 | D3D11 软件渲染截图（Light / Dark / High Contrast / RTL / 窄窗口溢出，落盘 `D:/LnvBuild/neon/`，不入仓库） | `ui.workbench.toolbar_statusbar_snapshots` |

## 实测中发现并修复的问题

1. **`ui_events.c` `POINTER_DOWN` 抢占/清空焦点**：真实鼠标点击测试立即抓出 `ui_events.c` 在 `POINTER_DOWN` 时无条件把焦点移给 `ToolBar`（或因 `StatusBar` 不可聚焦而清空 `focused_node`）；现改为直接命中 `ToolBar`/`StatusBar` 本身时保留原键盘焦点（命中内部 `CUSTOM` 子控件如搜索框仍正常获取焦点）。
2. **`ToolBar.json` / `StatusBar.json` `content`**：改为 `"multiple"` 以合法持有 `CUSTOM` 子节点。
3. **`metadata/metadata.schema.json`**：新增语义角色 `"tool_bar"` / `"status_bar"`。

## 本机验证（Windows Clang 21，未推送 / 未开 PR）

- `lnv_ui_tests ui.workbench. ui.core ui.events ui.widgets. ui.pro. ui.semantics`：**`184 tests, 0 failed`**（含 `4096` 命令 500 次按键派发 `0.95 ms`）；
- `lnv_header_cpp`、`lnv_all_cpp_unity`：构建通过；
- `tools/checks/check_abi.py --check`：`719 baseline functions, 1071 baseline constants, 325 experimental types`，exit 0；
- `tools/checks/check_repo.py`（带 `LNV_DXC` 与 `LNV_SPIRV_CROSS`）：`Repository checks passed.`，exit 0；
- `tools/amalgamate/amalgamate.py --profile full --check-reproducible`：`two runs are identical (2519 files)`，exit 0；
- D3D11 软件渲染快照（仓外）：`D:/LnvBuild/neon/wb03_{light,dark,hc,rtl,overflow}.ppm`（各 `138,254 B`，色彩数 `120/119/113/124/18`）。
- 尚未验证 / 待补项：macOS / Linux / Android / Metal / GLES3 / TSan / 共享库导出（待开 PR 后交 CI），Windows UIA 客户端实测（本机未跑），`ui_workbench_chrome` 四后端 Golden 与 `overflow` 自定义子节点弹窗迁移模式（当前按隐藏实现，待开 PR 前按需补齐）。
