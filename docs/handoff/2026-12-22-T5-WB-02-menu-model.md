# 2026-12-22 · T5-WB-02 `LnvMenuModel` + `MenuBar` + `LnvApp` 绑定 + macOS `NSMenu` 桥接（RFC-0028 §2）

- 分支：`neon/T5-WB-02-menu-model`（第 090 轮已合并 `neon/T5-WB-04-command-palette` `fa109630f` → `b7c9cc5a3`，仅推分支，不开 PR）
- 状态：`in progress`（WSL ASan+UBSan 编译与验证见下文；macOS 运行时与真实弹窗 App 绑定未测）
- 说明：下表严格逐条对照 RFC-0028 §2.1–§2.4；未实现或仅部分实现的条目均如实标注 **没做** 或 **部分完成**，不写为已完成。

## RFC-0028 §2 逐条核对表

| 编号 | 要求（RFC-0028 §2） | 代码位置 | 对应测试 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| MM-01 | `lnv_menu_model_create` 深拷贝并校验：顶层全为 `SUBMENU`、限 32 顶层、深度 ≤ 8、总项 ≤ 512、标签 ≤ 256B、零 `flags`/`reserved0`/`reserved1` | `src/ui/ui_menu_model.c:113-160, 192, 240, 311` | `ui.workbench.menu_model_validation_and_observers` | 已实现（已测） |
| MM-02 | 角色约束：`SERVICES`/`WINDOW_MENU`/`HELP_MENU` 仅 `SUBMENU` 且各 ≤ 1；`TOGGLE_FULLSCREEN` 仅 `COMMAND`；数值对齐 `LnvAppMenuRole` `0..19` | `src/ui/ui_menu_model.c:161-245`、`src/app/app_menu_bridge.c`（`_Static_assert`） | `ui.workbench.menu_model_validation_and_observers`、`app.menu.role_alignment` | 已实现（已测） |
| MM-03 | `lnv_menu_model_set_items` 原子替换并通知所有绑定 `MenuBar` 与 `LnvApp`；校验失败或 OOM 时保留旧内容 | `src/ui/ui_menu_model.c:346` | `ui.workbench.menu_model_validation_and_observers` | 已实现（已测） |
| MM-04 | `lnv_menu_model_destroy` NULL 安全，销毁前经内部观察者自动解绑全部 `MenuBar` 与 `LnvApp` | `src/ui/ui_menu_model.c:374, 445-477`、`src/ui/widgets/widget_menu_bar.c:502`、`src/app/app_menu_bridge.c:971` | `ui.workbench.menu_model_validation_and_observers`、`ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | 已实现（已测） |
| MB-01 | `MenuBar` 元数据（ID 45、`LNV_ROLE_MENU_BAR = 38u`、`autoHideOnNativeAppMenu` 默认 `true`、`showMnemonics` `auto`/`always`/`never` 默认 `auto`），归入 `LNV_WIDGETS_PRO` | `metadata/widgets/MenuBar.json`、`src/ui/widgets/widget_menu_bar.c:736, 835` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | 已实现（已测） |
| MB-02 | `lnv_menu_bar_set_model(ui, menu_bar, model)` 支持绑定与传 `NULL` 清空，校验句柄与不可变期 | `src/ui/widgets/widget_menu_bar.c:923-936` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | 已实现（已测） |
| MB-03 | 打开/激活瞬时捕获 `previous_focus`；所有 `COMMAND` 按 `previous_focus` 解析；触发前先关弹层归还焦点再执行；`previous_focus` 已销毁回落 `{0}` | `src/ui/widgets/widget_menu_bar.c:288-315, 368, 467, 558, 619`（通过生成式句柄 `lnv_ui_get_node_` 判活，未单独挂节点销毁监听） | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | 已实现（已测） |
| MB-04 | Windows/Linux 自动过滤仅 macOS OS 直连角色（`SERVICES`/`HIDE`/`HIDE_OTHERS`/`SHOW_ALL` 且 `command_name == NULL`）及 `platform_mask` 不匹配项，并折叠相邻/首尾多余分隔符 | `src/ui/widgets/widget_menu_bar.c:124-137, 233, 346` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | 已实现（已测） |
| MB-05 | 鼠标点击顶层展开下拉、悬停无缝切换另一顶层菜单 | `src/ui/widgets/widget_menu_bar.c`（`POINTER_DOWN` / `POINTER_MOVE`） | `ui.workbench.menubar_randomized_invariants` | 已实现（已测） |
| MB-06 | 左 `Alt` 单独按下并抬起（无其他键/指针介入）或 `F10` 进入/退出菜单栏焦点态并归还 `previous_focus`；`Esc` 关闭并归还焦点 | `src/ui/widgets/widget_menu_bar.c:540-563, 586, 614-627` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | 已实现（已测） |
| MB-07 | AltGr 与 IME 保护：单独右 `Alt`/`AltGr`（含 `Ctrl+Alt` 合成）不激活；`AltGr+字母` 与 IME 组合态不触发助记键 | `src/ui/widgets/widget_menu_bar.c:537-549, 568-571, 608-615` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | **部分完成**（已检 `RALT`/`CTRL`/`SUPER`/`ime_composing`；**没做**：未额外根据“该按键是否产生 `TEXT_INPUT` 字符”抑制助记键） |
| MB-08 | `&` 助记键解析与 `&&` 转义；`Alt+<助记字母>` 展开对应顶层；`showMnemonics` 控制下划线 | `src/ui/widgets/widget_menu_bar.c:84-101, 238, 568-580, 736` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y`、`ui.workbench.menubar_snapshots_and_pixels` | 已实现（已测） |
| MB-09 | `Left`/`Right` 切换顶层菜单（RTL 自动镜像）；`Up`/`Down` 跳分隔符；`Right`（RTL 为 `Left`）展开子菜单；`Left`（RTL 为 `Right`）关闭子菜单或切上一顶层 | `src/ui/widgets/widget_menu_bar.c:588-604`（仅顶层切换）；子菜单内部方向键依赖 `src/ui/widgets/widget_menu.c` | `ui.workbench.menubar_randomized_invariants`、`ui.workbench.menubar_snapshots_and_pixels` | **部分完成**（顶层镜像已测；**没做**：未在 `MenuBar` 级别联动验证子菜单内 `Left` 退回上级并继续切上一顶层） |
| MB-10 | 标准编辑角色（`UNDO`/`REDO`/`CUT`/`COPY`/`PASTE`/`SELECT_ALL`）先交 `previous_focus` 文本控件（`TextField`/`TextArea`），仅未消费时再执行 `command_name`，避免双分派 | `src/ui/widgets/widget_menu_bar.c:259-269, 293-307` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y`（仅验证 `COPY` 交 `TextField` 且不双分派） | **部分完成**（**没做**：若 `previous_focus` 为文本控件但未消费该编辑键，当前直接 `return`，不会回退执行 `command_name`） |
| MB-11 | 无障碍语义：`LNV_ROLE_MENU_BAR = 38u`，顶层虚拟子项 `LNV_ROLE_MENU_ITEM`（带 `EXPANDED`/`EXPAND`/`COLLAPSE`），弹层复用 `MENU`/`MENU_ITEM`/`SEPARATOR` | `src/ui/widgets/widget_menu_bar.c:835-882` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | 已实现（已测） |
| MB-12 | 生命周期与重入：打开时改模型、回调里销毁 `MenuBar`、模型比窗口先销毁 | `src/ui/widgets/widget_menu_bar.c:502-516` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y`、`ui.workbench.menubar_randomized_invariants` | 已实现（已测；但随机不变量未并入 `test_ui_event_invariants.c`） |
| MB-13 | 可见 UI 快照/像素断言（合成 TTF，Dark 100% 展开下拉、Light 200%、RTL 100%） | 离屏软件渲染 | `ui.workbench.menubar_snapshots_and_pixels` | 已实现（Windows 已测） |
| AP-01 | `lnv_app_set_menu_model(app, model)`：Win/Linux 仅绑定已有 `MenuBar`（绝不注入节点；无 `MenuBar` 每窗口记一次警告）；传 `NULL` 解绑 | `src/app/app_menu_bridge.c:927-945, 1051` | `app.menu.role_alignment`（仅 `NULL` 参数校验） | **未在测试中覆盖**（无头单测未建真实 `LnvApp` 窗口验证绑定、多窗同步与单次警告） |
| AP-02 | macOS 隐藏 `autoHideOnNativeAppMenu == true` 的 `MenuBar` | `src/ui/widgets/widget_menu_bar.c:166-168, 908`、`src/app/app_menu_bridge.c:933` | 无 | **未测**（需 macOS 环境） |
| AP-03 | macOS 自动应用菜单归位：首顶层不含 `SERVICES`/`HIDE` 时生成应用菜单（标题取 `app_name`），迁移 `ABOUT`/`SETTINGS`/`QUIT`、折叠多余分隔符、丢弃空菜单、补齐 `SERVICES`/`HIDE`/`HIDE_OTHERS`/`SHOW_ALL`；显式应用菜单原样保留 | `src/app/app_menu_bridge.c:79-98, 128-157, 420-454, 617-641, 655-794` | `app.menu.macos_auto_relocation_and_shortcuts`、`app.menu.macos_custom_app_menu_preserved` | 已实现（翻译层已测） |
| AP-04 | `WINDOW_MENU`/`HELP_MENU`/`TOGGLE_FULLSCREEN` 原位保留并直连 `NSApp` | `src/app/app_menu_bridge.c:86-98, 448-454, 727-729` | `app.menu.macos_auto_relocation_and_shortcuts`（翻译层） | 翻译层已测；真实 `NSMenu` selector **未测**（需 macOS） |
| AP-05 | 仅将 `chords[0]` 单段快捷键写入 `LnvAppMenuItem::shortcut`（两段连按与 `chords[1..3]` 留给 `LnvUi` 键位调度器） | `src/app/app_menu_bridge.c:349-360` | `app.menu.macos_auto_relocation_and_shortcuts` | 已实现（翻译层已测） |
| AP-06 | 监听命令变更，增量调用 `lnv_platform_app_menu_set_item_state` 同步 enabled/checked；结构变化重建菜单 | `src/app/app_menu_bridge.c:883-925` | 无 | **未测**（需 macOS / 假平台后端） |
| AP-07 | `LNV_EVENT_APP_MENU_ACTIVATED` 派发（遵循 RFC-0026 §7.1 `target_window_id` 及焦点/文档版本守卫，避免与 `lnv_app_route_app_menu_` 双分派） | `src/app/app_menu_bridge.c:1016-1047` | 无 | **部分完成 / 没做**（已避开 `QUIT`/edit/`CLOSE_WINDOW` 双分派；**没做**：普通命令以 `no_scope = {0u}` 在 `active_ui` 查找，未按 `target_window_id` 与焦点/文档版本守卫校验） |

## 本轮验证结果

- **合并**：已并入 `neon/T5-WB-04-command-palette`（`fa109630f`）→ `b7c9cc5a3`，冲突仅在生成文件 `schemas/layout.schema.json` 与 `src/layout/sema/generated/layout_schema_tables.c`（已重跑 `python tools/metagen/metagen.py --out .` 重新生成，无手工拼接）。
- **`tests/golden/golden_ui.c`**：核对全部 `ui_g_run_*` 均位于 `#if defined(LNV_GOLDEN_D3D11)`（第 4311 行）之前，无需挪动。
- **WSL `Lunivect-CI` ASan+UBSan（Clang 18.1.3，`nice -n 19 -j 4`）**：
  - `lnv_golden_tests` 与 `lnv_ui_tests` 编译链接通过（无条件编过 `golden_ui.c`）；
  - `lnv_ui_tests --filter ui.workbench.`：**`88 tests, 0 failed`**（含 `menu_model_validation_and_observers`、`menubar_focus_altgr_mnemonics_and_a11y`、`menubar_randomized_invariants`、`menubar_snapshots_and_pixels`）；
  - `lnv_ui_tests --filter ui.widgets.overlays.menu_cascade`：**`1 tests, 0 failed`**。

## 历史验证结果（合并前 Windows Clang 21 Debug）

- `lnv_ui_tests.exe ui.workbench.`：**33 tests, 0 failed**
- `lnv_app_tests.exe app.menu. app.args app.oom.`：**10 tests, 0 failed**
- `python tools/checks/check_abi.py --check`：**passed**（719 baseline functions, 1071 baseline constants, 336 experimental types, 0 back-references）
- `python tools/checks/check_repo.py`：**Repository checks passed.**

## 未验证说明

- **未在 macOS 上测试**：无 Cocoa/AppKit 运行时，真实 `NSMenu` 挂载、隐藏内嵌 `MenuBar`、快捷键拦截、`set_item_state` 增量刷新与 `LNV_EVENT_APP_MENU_ACTIVATED` 派发待 macOS CI/真机验证。
- **未在 Android / Linux 真窗口上测试**：Win/Linux `lnv_app_set_menu_model` 的多窗同步与无 `MenuBar` 单次警告仅走读编译，未弹窗测试。
