# 2026-12-22 · T5-WB-02 `LnvMenuModel` + `MenuBar` + `LnvApp` 绑定 + macOS `NSMenu` 桥接（RFC-0028 §2）

- 分支：`neon/T5-WB-02-menu-model`（PR #431）
- 状态：`in progress`（审查提出的问题已修改，待原审查者复核；未在 macOS 上测试，`KI-332`）
- 2026-12-23（Claude）：按 PR #431 的审查修改。菜单栏控件重写，应用桥接改了绑定和更新的时机。下表是现在的情况，取代第一版的表。第一版把 MB-03、MB-05、MB-06、MB-12 写成“已实现（已测）”，与实际不符：当时子菜单打不开，鼠标打开会丢焦点，用 `Esc` 或点外面关闭后状态是错的，还有三处释放后使用。

## RFC-0028 §2 逐条核对

测试名省去前缀：`mb.*` 是 `ui.workbench.menubar.*`（`tests/ui/test_menu_bar.c`，26 个），`app.*` 是 `conformance.app.menu.*`（`tests/app/test_app_menu_windows.c`，12 个，需要显示环境）。

| 编号 | 要求 | 测试 | 状态 |
| :--- | :--- | :--- | :--- |
| MM-01–03 | 模型校验、上限、角色约束、原子替换 | `ui.workbench.menu_model_validation_and_observers`、`mb.model_limits`、`app.menu.role_alignment` | implemented (untested on macOS) |
| MM-04 | 销毁模型时自动解绑；观察者里可以再改模型、销毁模型或菜单栏 | `mb.reentrancy`、`mb.command_destroys`、`app.native_model_changes` | implemented (untested on macOS) |
| MB-01、02 | 元数据、绑定与清空 | `mb.model_switch`、`ui.workbench.menubar_focus_altgr_mnemonics_and_a11y` | implemented (untested on macOS) |
| MB-03 | 命令按原焦点解析；先归还焦点再执行；鼠标打开不抢焦点 | `mb.mouse`、`mb.escape`、`mb.edit_roles` | implemented (untested on macOS) |
| MB-04 | 过滤 macOS 专用角色和平台掩码，折叠分隔符 | `mb.separators_and_platforms` | implemented (untested on macOS) |
| MB-05 | 点击展开、悬停切换、再点关闭；只认左键；菜单栏可以在窗口任何位置 | `mb.mouse`、`mb.offset`、`mb.outside` | implemented (untested on macOS) |
| MB-06 | 左 `Alt` 单按、`F10` 进出；`Esc` 归还焦点；去别处时菜单模式结束 | `mb.menu_mode`、`mb.alt_tap`、`mb.escape`、`mb.tool_bar_press` | implemented (untested on macOS) |
| MB-07 | AltGr 与输入法保护 | `mb.alt_tap` | implemented (untested on macOS)；不看该键是否产生字符，只看右 Alt、Ctrl+Alt 和输入法组合 |
| MB-08 | 助记键与下划线 | `mb.keys_in_dropdown`、`ui.workbench.menubar_snapshots_and_pixels` | implemented (untested on macOS)；下拉条目和非 ASCII 字母没有，`KI-331` |
| MB-09 | 左右键切换顶层、进出子菜单，RTL 镜像 | `mb.keys_in_dropdown`、`mb.submenu`、`mb.rtl` | implemented (untested on macOS) |
| MB-10 | 编辑角色先给文本控件，没有消费才执行命令，只执行一次 | `mb.edit_roles` | implemented (untested on macOS) |
| MB-11 | 无障碍语义；读屏能看到 `F10` 后选中的顶层菜单 | `mb.menu_mode`、`mb.offset`、`mb.overflow` | implemented (untested on macOS)；没有用读屏软件听过 |
| MB-12 | 打开时改模型、回调里销毁菜单栏或模型 | `mb.reentrancy`、`mb.click_while_model_changes`、`mb.command_destroys`、`mb.two_bars` | implemented (untested on macOS) |
| MB-13 | 像素断言 | `ui.workbench.menubar_snapshots_and_pixels` | implemented (untested on macOS) |
| MB-14 | 放不下的顶层菜单收进末尾的“»” | `mb.overflow` | implemented (untested on macOS) |
| AP-01 | 绑定全部窗口的菜单栏，包括以后创建的；应用自己绑了模型的不动；没有菜单栏时每窗口警告一次 | `app.late_bars`、`app.own_model`、`app.missing_bar_warning`、`app.bind_oom`、`app.destroyed_while_binding` | implemented (untested on macOS) |
| AP-02 | 平台接受菜单以后才隐藏 `autoHideOnNativeAppMenu` 的菜单栏 | `app.native_refused` | implemented (untested on macOS) |
| AP-03–05 | 应用菜单归位、系统角色、只下发单段快捷键 | `app.menu.macos_*` | implemented (untested on macOS) |
| AP-06 | 命令、焦点、模型变化一起更新，一批事件最多重建一次，内容相同不推送，只有启用和勾选不同走增量 | `app.native_batches`、`app.native_scope` | implemented (untested on macOS) |
| AP-07 | 按 `target_window_id` 派发；浮动面板算它所属的窗口；`QUIT`、`CLOSE_WINDOW` 有命令时执行命令；编辑角色按命令名执行 | `app.native_target`、`app.native_command_roles`、`app.native_edit_roles` | implemented (untested on macOS) |

## 和第一版不同的行为

- 菜单栏不是 Tab 停靠点（`tabIndex` 默认 -1），用 `Alt` 或 `F10` 进入。
- 从编辑器用 `Alt+字母` 打开的菜单，按一次 `Esc` 回到编辑器；从菜单栏打开的，第一次 `Esc` 回到菜单栏。
- 没有命令的 `QUIT`、`MINIMIZE` 等角色在窗口内菜单里有文字、置灰，因为没有代码执行它们。
- 长下拉不盖住菜单栏，限高后可以滚动。
- `lnv_app_set_menu_model` 出错时模型仍然绑定：平台不接受菜单时由窗口内菜单栏显示；绑定失败的菜单栏下次再试。写进了 `app.h`。
- 有 `role` 又有 `command_name` 的条目做什么，写进了 `ui_workbench.h`。
- macOS 上没有应用菜单的模型最多 31 个顶层菜单，因为要自动加一个。32 个时返回 `LNV_ERR_LIMIT_EXCEEDED`，由窗口内菜单栏显示。

核心文件的改动：`ui_events.c` 点击不抢焦点的名单、窗口失焦时通知菜单栏、原生编辑角色排队（约 20 行）；`ui_popup.c` 里菜单栏下拉的对齐和限高；`ui_internal.h` 两个字段。

## 验证（2026-12-23，本地，已合并 main `0927f5cfa`）

- Windows（MSVC，Debug）：`lnv_ui_tests`、`lnv_app_tests`、`lnv_all_cpp_unity`、`lnv_amal_full`、`lnv_amal_full_cpp` 编译通过；全部界面组通过，其中 `ui.workbench` 117 个；`app.menu.` 3 个通过。Windows 上没有跑需要窗口的应用测试。
- Linux（Clang，ASan+UBSan，lavapipe）：全部界面组通过（403 个，`ui.workbench` 117 个）；`app.menu.` 3 个和 `conformance.app.menu.` 12 个在 Xvfb 下通过；`conformance.app.` 全部 48 个通过。审查者的探针改成现在的推送时机后重跑，除“32 个顶层菜单”一条外都符合预期，那一条见下。
- GCC `-O2 -Wall -Wextra -Wshadow -Wnull-dereference -Werror`：界面源码和测试没有警告。
- `check_repo.py`、`check_abi.py --check`、`known_issues.py check` 通过。
- 改坏实验：108 处，全部被发现。其中 53 处是审查用过的（当时发现 19 处），55 处针对新代码，包括 M11 的三种释放后使用，都由 ASan 报出。第一遍漏掉 6 处，补了检查后重做。菜单栏被释放（M11 的第一种）有两层保护，去掉一层看不出来，算的是两层都去掉。另有 1 处改了不影响行为，不计入。

## 没有测

- macOS：真实 `NSMenu`、AppKit 截获快捷键、系统子菜单、菜单展开期间的变化（`KI-332`）。桥接是在 Linux 上替换平台函数测的。
- 真实桌面上的 Alt+Tab、输入法、AltGr 键盘和读屏软件；测试用的是模拟事件。
- Android。

## 登记的问题

- `KI-331`：下拉条目没有助记键，顶层助记键只认 ASCII。
- `KI-332`：macOS 真机未测。
- `KI-333`：macOS 上普通菜单命令跑在同一批按键前面（读代码发现，原来就有）。
- `KI-373`、`KI-374`、`KI-375`：独立复核（`6133234aa`）留下的小问题，没有修。

## 复核之后（2026-12-23）

- `lnv_app_create` 失败时漏掉 `app_name`，`theme_options->size` 不对时漏掉单实例对象；所有失败出口现在用同一个清理函数。`app_name` 分配失败时返回 `LNV_ERR_OUT_OF_MEMORY`，原来是忽略（`app.oom.create_with_name`）。
- macOS 应用菜单里的应用名：`&` 原来被当成助记键标记去掉；252 字节以上的名字会让整个原生菜单被拒绝，或从字符中间切开。现在原样显示，放不下时按字符边界截断（`app.menu.macos_app_name`）。
