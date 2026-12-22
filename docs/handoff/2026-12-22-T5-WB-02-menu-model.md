# 2026-12-22 · T5-WB-02 `LnvMenuModel` + `MenuBar` + `LnvApp` 绑定 + macOS `NSMenu` 桥接（RFC-0028 §2）

- 分支：`neon/T5-WB-02-menu-model`（基于 `neon/T5-WB-04-command-palette` `7e0e4fad0`，仅推分支，不开 PR）
- 状态：`in progress`

## RFC-0028 §2 要求清单与测试映射

| 编号 | 要求（RFC-0028 §2 / §11） | 实现要点 | 对应测试（完成后填入） |
| :--- | :--- | :--- | :--- |
| MM-01 | `lnv_menu_model_create` 校验并深拷贝 `top_menus`（顶层全为 SUBMENU、限 32 顶层、深度 8、总项 512、标签 ≤ 256B、零 flags/reserved、角色约束：`SERVICES`/`WINDOW_MENU`/`HELP_MENU` 仅 SUBMENU 且各 ≤ 1，`TOGGLE_FULLSCREEN` 仅 COMMAND） | 独立 `src/ui/ui_menu_model.c`；全量校验后再提交，失败 `*out_model = NULL` | 待填 |
| MM-02 | `lnv_menu_model_set_items` 原子替换并通知所有绑定 `MenuBar` 与 `LnvApp`；错误/OOM 时保留旧内容 | 观察者链表扇出通知；先建新树成功再交换 | 待填 |
| MM-03 | `lnv_menu_model_destroy` NULL 安全，自动从所有绑定的 `MenuBar` 与 `LnvApp` 解绑 | 内部 observer 链表逐个调用回调后释放，模型先销毁不悬空 | 待填 |
| MM-04 | `LnvMenuModelItem::role` 对齐 `RFC-0026 §7.3` `LnvAppMenuRole` `0u..19u`（`UI` 不依赖 `platform`） | `tests/app/` 加 `_Static_assert`/断言锁死等价 | 待填 |
| MB-01 | `MenuBar` 元数据（ID 45、`LNV_ROLE_MENU_BAR = 38u`、`autoHideOnNativeAppMenu` 默认 `true`、`showMnemonics` `auto`/`always`/`never` 默认 `auto`）归入 `LNV_WIDGETS_PRO` | `metadata/widgets/MenuBar.json` + `metagen.py` | 待填 |
| MB-02 | `lnv_menu_bar_set_model(ui, menu_bar, model)` 支持绑定与传 `NULL` 清空，校验句柄与不可变期 | `src/ui/widgets/widget_menu_bar.c`；注册/注销 model observer | 待填 |
| MB-03 | 打开/激活瞬时捕获 `previous_focus`；所有 `COMMAND` 解析一律以 `previous_focus` 为作用域；触发前先关弹层归还焦点再执行 | 若 `previous_focus` 已销毁回落 `{0}` | 待填 |
| MB-04 | Windows/Linux 自动过滤仅 macOS OS 直连角色（`SERVICES`/`HIDE`/`HIDE_OTHERS`/`SHOW_ALL` 且 `command_name == NULL`）及 `platform_mask` 不匹配项，并折叠相邻/首尾分隔符 | 构建弹出 `Menu` 时过滤并折叠 | 待填 |
| MB-05 | 鼠标点击顶层展开下拉、悬停无缝切换另一顶层菜单 | `POINTER_DOWN` / `POINTER_MOVE` 命中顶层项 | 待填 |
| MB-06 | 左 `Alt` 单按抬起 / `F10` 激活与退出并归还 `previous_focus`；`Esc` 关闭并归还焦点 | 跟踪 `left_alt_sole` 状态，期间有其他按键/指针则失效 | 待填 |
| MB-07 | AltGr 保护：单独右 `Alt` / `AltGr`（含 `Ctrl+Alt` 合成）不激活；`AltGr+字母` 与 IME 组合态不触发助记键 | 检测 `LNV_SCANCODE_RALT`、`LNV_MOD_CTRL`、`ui->ime_composing` | 待填 |
| MB-08 | `&` 助记键解析与 `&&` 转义；`showMnemonics` 为 `auto`/`always`/`never` 控制下划线显示 | 渲染剥离 `&` 并在活跃/always 时画下划线 | 待填 |
| MB-09 | 方向键导航与 RTL 镜像：`Left`/`Right` 切顶层（RTL 反转）、`Up`/`Down` 跳分隔符、`Right`/`Left` 开/关子菜单 | 弹出 `Menu` 与 `MenuBar` 协作 | 待填 |
| MB-10 | 标准编辑角色（`UNDO`/`REDO`/`CUT`/`COPY`/`PASTE`/`SELECT_ALL`）先交 `previous_focus` 文本控件（`TextField`/`TextArea`），未消费再执行 `command_name` | 避免双分派 | 待填 |
| MB-11 | 无障碍语义：`LNV_ROLE_MENU_BAR = 38u`，顶层子项 `LNV_ROLE_MENU_ITEM`（带 `EXPANDED`），下拉复用 `MENU`/`MENU_ITEM`/`SEPARATOR` | `sem_virtual_children_` + `sem_info_` + `sem_action_` | 待填 |
| MB-12 | 生命周期回归：打开时改模型、回调里销毁菜单或窗口、模型比窗口先销毁 | 独立单元测试 + 将 `MenuBar` 加入 `ui.invariants.` 随机测试 | 待填 |
| MB-13 | 可见 UI 快照/像素断言（加载合成多脚本 TTF，Dark/Light 100%/200%、RTL、展开下拉菜单） | 离屏软件渲染 + 像素断言 + 肉眼核对 PNG | 待填 |
| AP-01 | `lnv_app_set_menu_model(app, model)`：Win/Linux 仅绑定树中已有 `MenuBar`（绝不注入节点；无 `MenuBar` 则每窗口记一次警告）；macOS 隐藏 `autoHideOnNativeAppMenu == true` 的 `MenuBar` | `src/app/app_menu_bridge.c` 或 `src/app/app.c` | 待填 |
| AP-02 | macOS 自动应用菜单归位：未显式提供应用菜单（首顶层无 `SERVICES`/`HIDE`）时自动生成应用菜单，迁移 `ABOUT`/`SETTINGS`/`QUIT` 并折叠原菜单多余分隔符，按 HIG 补齐 `SERVICES`/`HIDE`/`HIDE_OTHERS`/`SHOW_ALL` | 纯函数 `lnv_app_menu_translate_model_` 便于全平台宿主单测验证树结构 | 待填 |
| AP-03 | macOS 快捷键与状态同步：仅 `chords[0]` 单段快捷键写入 `LnvAppMenuItem::shortcut`（两段连按/次级绑定交 `LnvUi`）；监听命令变更调用 `lnv_platform_app_menu_set_item_state` 同步 enabled/checked；路由 `LNV_EVENT_APP_MENU_ACTIVATED` | 本机 Windows 无 Cocoa 运行时，macOS 真 `NSMenu` 行为标注待 CI 验证 | 待填 |
