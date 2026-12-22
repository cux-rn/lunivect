# 2026-12-22 · T5-WB-02 `LnvMenuModel` + `MenuBar` + `LnvApp` 绑定 + macOS `NSMenu` 桥接（RFC-0028 §2）

- 分支：`neon/T5-WB-02-menu-model`（基于 `neon/T5-WB-04-command-palette` `7e0e4fad0`，仅推分支，不开 PR）
- 状态：`implemented (untested on macOS/Linux/Android/WSL ASan/TSan)`
- 已推提交：`adb99b523`（清单）→ `8b490d540`（`LnvMenuModel` + `MenuBar`）→ 本提交（`LnvApp` 绑定 + macOS `NSMenu` 翻译桥接 + 单测）

## RFC-0028 §2 要求清单与测试映射

| 编号 | 要求（RFC-0028 §2 / §11） | 实现要点 | 对应测试 |
| :--- | :--- | :--- | :--- |
| MM-01 | `lnv_menu_model_create` 校验并深拷贝 `top_menus`（顶层全为 SUBMENU、限 32 顶层、深度 8、总项 512、标签 ≤ 256B、零 flags/reserved、角色约束：`SERVICES`/`WINDOW_MENU`/`HELP_MENU` 仅 SUBMENU 且各 ≤ 1，`TOGGLE_FULLSCREEN` 仅 COMMAND） | `src/ui/ui_menu_model.c`；全量校验后再提交，失败 `*out_model = NULL` | `ui.workbench.menu_model_validation_and_observers` |
| MM-02 | `lnv_menu_model_set_items` 原子替换并通知所有绑定 `MenuBar` 与 `LnvApp`；错误/OOM 时保留旧内容 | 观察者链表扇出通知；先建新树成功再交换 | `ui.workbench.menu_model_validation_and_observers` |
| MM-03 | `lnv_menu_model_destroy` NULL 安全，自动从所有绑定的 `MenuBar` 与 `LnvApp` 解绑 | 内部 observer 链表逐个调用 `destroyed=true` 后释放 | `ui.workbench.menu_model_validation_and_observers`、`ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` |
| MM-04 | `LnvMenuModelItem::role` 对齐 `RFC-0026 §7.3` `LnvAppMenuRole` `0u..19u`（`UI` 不依赖 `platform`） | `_Static_assert` 锁死全部上限常量，运行时校验 `0u..19u` | `app.menu.role_alignment` |
| MB-01 | `MenuBar` 元数据（ID 45、`LNV_ROLE_MENU_BAR = 38u`、`autoHideOnNativeAppMenu` 默认 `true`、`showMnemonics` `auto`/`always`/`never` 默认 `auto`）归入 `LNV_WIDGETS_PRO` | `metadata/widgets/MenuBar.json` + `metagen.py` + `src/app/a11y_win32.cpp` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` |
| MB-02 | `lnv_menu_bar_set_model(ui, menu_bar, model)` 支持绑定与传 `NULL` 清空，校验句柄与不可变期 | `src/ui/widgets/widget_menu_bar.c` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` |
| MB-03 | 打开/激活瞬时捕获 `previous_focus`；所有 `COMMAND` 解析一律以 `previous_focus` 为作用域；触发前先关弹层归还焦点再执行 | 若 `previous_focus` 已销毁回落 `{0}` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` |
| MB-04 | Windows/Linux 自动过滤仅 macOS OS 直连角色（`SERVICES`/`HIDE`/`HIDE_OTHERS`/`SHOW_ALL` 且 `command_name == NULL`）及 `platform_mask` 不匹配项，并折叠相邻/首尾分隔符 | 构建弹出 `Menu` 时过滤并折叠 | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` |
| MB-05 | 鼠标点击顶层展开下拉、悬停无缝切换另一顶层菜单 | `POINTER_DOWN` / `POINTER_MOVE` 命中顶层项 | `ui.workbench.menubar_randomized_invariants` |
| MB-06 | 左 `Alt` 单按抬起 / `F10` 激活与退出并归还 `previous_focus`；`Esc` 关闭并归还焦点 | `left_alt_armed` 状态跟踪 | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` |
| MB-07 | AltGr 保护：单独右 `Alt` / `AltGr`（含 `Ctrl+Alt` 合成）不激活；`AltGr+字母` 与 IME 组合态不触发助记键 | 检测 `LNV_SCANCODE_RALT`、`LNV_MOD_CTRL`、`ui->ime_composing` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` |
| MB-08 | `&` 助记键解析与 `&&` 转义；`showMnemonics` 为 `auto`/`always`/`never` 控制下划线显示 | 渲染剥离 `&` 并在活跃/always 时画下划线 | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y`、`ui.workbench.menubar_snapshots_and_pixels` |
| MB-09 | 方向键导航与 RTL 镜像：`Left`/`Right` 切顶层（RTL 反转）、`Up`/`Down` 跳分隔符 | `lnv_wmb_root_key_cb_` + `lnv_wmb_arrange_` | `ui.workbench.menubar_randomized_invariants`、`ui.workbench.menubar_snapshots_and_pixels` |
| MB-10 | 标准编辑角色（`UNDO`/`REDO`/`CUT`/`COPY`/`PASTE`/`SELECT_ALL`）先交 `previous_focus` 文本控件（`TextField`/`TextArea`），避免双分派 | `lnv_wmb_drop_click_cb_` + 缺省角色显示标签 `lnv_wmb_edit_role_label_` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y`（验证 `COPY` 交 `TextField` 且 `copy_cmd_hits == 0`） |
| MB-11 | 无障碍语义：`LNV_ROLE_MENU_BAR = 38u`，顶层子项 `LNV_ROLE_MENU_ITEM`（带 `EXPANDED`），下拉复用 `MENU`/`MENU_ITEM`/`SEPARATOR` | `lnv_wmb_sem_virtual_children_` + `lnv_wmb_sem_info_`（`sub_id == 0` 返回 `LNV_OK`）+ `lnv_wmb_sem_action_` | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` |
| MB-12 | 生命周期回归：打开时改模型、回调里销毁 `MenuBar`、模型比窗口先销毁 | `test_mb_focus_altgr_mnemonics_and_a11y` + 300 步随机不变量 | `ui.workbench.menubar_focus_altgr_mnemonics_and_a11y`、`ui.workbench.menubar_randomized_invariants` |
| MB-13 | 可见 UI 快照/像素断言（加载合成多脚本 TTF，Dark 100% 展开下拉、Light 200%、RTL 100%） | 离屏软件渲染 + 像素断言 + 肉眼核对 PNG（修复了容器拉伸高度与跨用例残留下拉） | `ui.workbench.menubar_snapshots_and_pixels` |
| AP-01 | `lnv_app_set_menu_model(app, model)`：Win/Linux 仅绑定树中已有 `MenuBar`（绝不注入节点；无 `MenuBar` 则每窗口记一次警告）；macOS 隐藏 `autoHideOnNativeAppMenu == true` 的 `MenuBar` | `src/app/app_menu_bridge.c` + `src/app/app.c` 生命周期钩子（`app_name` 拷贝、焦点切换、窗口销毁、App 销毁前解绑） | `app.menu.role_alignment`（参数校验）；真实 Win/Linux 窗口绑定与日志告警未在无头单测中弹窗验证 |
| AP-02 | macOS 自动应用菜单归位：首顶层无 `SERVICES`/`HIDE` 时自动生成应用菜单，迁移 `ABOUT`/`SETTINGS`/`QUIT`，折叠原菜单多余分隔符并丢弃空菜单，按 HIG 补齐 `SERVICES`/`HIDE`/`HIDE_OTHERS`/`SHOW_ALL` | 纯函数 `lnv_app_menu_translate_model_`（无 OS 依赖，全平台宿主可测） | `app.menu.macos_auto_relocation_and_shortcuts`、`app.menu.macos_custom_app_menu_preserved` |
| AP-03 | macOS 快捷键与状态同步：仅 `chords[0]` 单段快捷键写入 `LnvAppMenuItem::shortcut`（`LNV_MOD_PRIMARY` 展开为 `LNV_MOD_SUPER`；两段连按不写入）；监听命令变更调用 `lnv_platform_app_menu_set_item_state` 同步 enabled/checked；路由 `LNV_EVENT_APP_MENU_ACTIVATED`（避免与 `lnv_app_route_app_menu_` 双分派） | `src/app/app_menu_bridge.c` | `app.menu.macos_auto_relocation_and_shortcuts`（翻译层）；macOS 真实 `NSMenu` 与命令点击回调待 CI 验证 |

## 验证结果（Windows Clang 21 Debug，`D:/LnvBuild/neon/t5-wb-03`）

- `lnv_ui_tests.exe ui.workbench.`：**33 tests, 0 failed**（含 `wb02_dark_100.png`、`wb02_light_200.png`、`wb02_rtl_100.png` 肉眼核对：28 DIP 顶栏、助记下划线、下拉对齐 `&File`、Light 200%、RTL 右对齐镜像均正常）
- `lnv_app_tests.exe app.menu. app.args app.oom.`：**10 tests, 0 failed**
- `python tools/checks/check_abi.py --check`：**passed**（719 baseline functions, 1071 baseline constants, 336 experimental types, 0 back-references）
- `python tools/checks/check_repo.py`（配齐 `LNV_DXC` / `LNV_SPIRV_CROSS`）：**Repository checks passed.**
- `python tools/amalgamate/amalgamate.py --profile full --out D:/LnvBuild/neon/t5-wb-03/amal-test`：生成成功，确认包含 `lnv_menu_model_create`、`lnv_menu_bar_set_model`、`lnv_app_set_menu_model`

## 未验证与说明

- **未在 macOS 上测试**：本机为 Windows，无 Cocoa/AppKit 运行时；真实 `NSMenu` 挂载、系统菜单归位视觉效果、快捷键拦截、`lnv_platform_app_menu_set_item_state` 增量刷新与 `LNV_EVENT_APP_MENU_ACTIVATED` 实机派发待 macOS CI 及真机核验。
- **未在 Linux / Android / WSL ASan/TSan 上测试**。
- **未弹窗跑真实 `LnvApp` 窗口绑定用例**：按本机规则不弹出可见窗口，因此 Win/Linux `lnv_app_set_menu_model` 的多窗同步与无 `MenuBar` 单次警告路径仅通过编译与纯逻辑走读，待 CI `conformance.app` 或后续无头测试覆盖。
- **`test_ui_event_invariants.c` 未合并至基线 `7e0e4fad0`**：因此 `MenuBar` 的 300 步随机不变量测试放在 `tests/ui/test_workbench_p2.c`（`ui.workbench.menubar_randomized_invariants`）内，后续与 `neon/T5-QA-event-invariants` 汇合时可并入主不变量套件。
