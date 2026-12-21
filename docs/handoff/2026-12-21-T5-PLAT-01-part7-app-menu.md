# 交接：T5-PLAT-01 第 7 部分 — 原生全局应用菜单栏（macOS `NSMenu`，RFC-0026 §7）

- **日期**：2026-12-21
- **任务**：`T5-PLAT-01` 第 7 部分（叠在 `neon/T5-PLAT-01-part6-outgoing-dnd` `90e9a8cc6` 之上）
- **分支**：`neon/T5-PLAT-01-part7-app-menu`
- **状态**：`in progress`（通用层、`host` 后端、`LnvApp` 焦点/编辑版本路由、macOS `app_menu_cocoa.m` 已编写；**本机为 Windows，macOS `NSMenu` 编译与运行未在本机测试，依赖 macOS CI 验证**；Windows / Linux 诚实报告 `caps_ex.app_menu == false` 并返回 `LNV_ERR_UNSUPPORTED`）

## 改动摘要

- 公共头与事件：
  - `include/lunivect/core/event.h` & `src/core/event.c`：新增 `LNV_EVENT_APP_MENU_ACTIVATED = 0x604u`（`"APP_MENU_ACTIVATED"`，`window_id` 固定为 `0u`）、`LnvAppMenuRole`（0..19，含 `SERVICES`/`WINDOW_MENU`/`HELP_MENU`/`TOGGLE_FULLSCREEN`）、`LnvAppMenuEventData`（不增大 `sizeof(LnvEvent)`）。
  - `include/lunivect/platform.h`：新增 `LnvAppMenuItemKind`、`LNV_APP_MENU_MAX_*`、`LnvAppMenuShortcut`、`LnvAppMenuItem`、`lnv_platform_set_app_menu`、`lnv_platform_app_menu_epoch`、`lnv_platform_app_menu_set_item_state`，并在 `LnvPlatformHostServices` 尾部追加 `set_app_menu` / `set_app_menu_item_state`（冻结 `LNV_PLATFORM_HOST_SERVICES_SIZE_1_0`）。
  - 重新生成 `docs/api/reference/`、`SKILL.md`、`llms-full.txt`、`schemas/api.schema.json`。
- 通用层与 `host` 后端（`src/platform/app_menu.c`、`platform.c`、`backend_host.c`）：
  - 整树预校验：顶层须为 `SUBMENU`、数量/深度/总项数/UTF-8 无控制字符上限、非零 `item_id` 唯一性、系统注册子菜单角色（`SERVICES`/`WINDOW_MENU`/`HELP_MENU` 仅 `SUBMENU` 各最多 1 个）、OS 直连与 `QUIT` 角色仅 `ACTION`、IME 安全快捷键（非 `F1..F12` 须含 `SUPER`/`CTRL`/`ALT`）、规范化小写快捷键唯一性、分隔符空字段校验。
  - 深拷贝镜像与唯一权威 `app_menu_epoch`：仅 `set_app_menu` 成功时 `+1`，`set_item_state` 永不递增；`host` 回调接收候选 `next_epoch`；出队时丢弃过期 `menu_epoch` 与已禁用项的激活事件；拒绝 `window_id != 0u` 的 `APP_MENU_ACTIVATED`。
  - 每窗口单调 `focus_edit_gen`（快照于入队时），供 `LnvApp` 拦截滞留编辑/关窗命令。
- macOS Cocoa 桥（`src/platform/app_menu_cocoa.m`，`-fno-objc-arc`）：
  - 预构建 `NSMenu` 树并逐项绑定创建时 `itemEpoch_`（绝不动态读取 `platform->app_menu_epoch`）；`NSMenuDelegate` 嵌套 `inMenuTracking` 计数与跟踪期延迟应用最后一次成功的新树/状态更新；销毁时取消跟踪、恢复默认菜单并清空系统子菜单引用与委托指针。
  - 绑定系统标准 selector（`hide:`/`hideOtherApplications:`/`unhideAllApplications:`/`performMiniaturize:`/`performZoom:`/`toggleFullScreen:`）与 `NSApp.servicesMenu`/`windowsMenu`/`helpMenu`。
  - 单次分派去重：针对 SDL3 Cocoa 先 `Cocoa_DispatchEvent` 后 `[super sendEvent:]` 的时序，按同泵周期登记的一次性 `(key, mods, repeat)` 令牌精准消费对应 `SDL_EVENT_KEY_DOWN`（绝不触碰 `TEXT_INPUT`/`TEXT_EDITING`）；`QUIT`（`item_id != 0`）仅发一次 `APP_MENU_ACTIVATED` 并抑制冗余 `SDL_EVENT_QUIT`。
  - 注册至 `src/platform/CMakeLists.txt`、`tools/amalgamate/amalgamate.py` 与 `tests/amalgamation/CMakeLists.txt`。
- `LnvUi` / `LnvApp` 焦点与编辑目标版本防误投（`src/ui/ui_internal.h`、`ui_events.c`、`widget_text_field.c`、`widget_text_area.c`、`src/app/app.c`）：
  - 内部 `focus_edit_version` 在焦点切换、`TextField`/`TextArea` 外部替换文本及窗口失焦时递增（无公共 API 变更）。
  - `LnvApp` 对未消费的焦点作用域角色（`UNDO`/`REDO`/`CUT`/`COPY`/`PASTE`/`SELECT_ALL`/`CLOSE_WINDOW`）严格核对 `target_window_id` 存活、仍为当前焦点窗口，且触发时刻 `focus_edit_gen` 与当前一致，否则安全丢弃。
- 测试：
  - `tests/platform/test_platform_host.c`：`platform.host.app_menu_validation_epoch_and_state`。
  - `tests/conformance/platform/test_platform_sdl3.c`：`conformance.platform.app_menu_native_contract`。
  - `tests/app/test_app.c`：`conformance.app.app_menu_focus_scoped_routing`。

## 验证与未测范围

- **Windows 本机（`win-msvc-debug` + `win-clang-debug` / LLVM 21.1.0）**：0 警告 0 错误；`lnv_platform_tests`、`lnv_app_tests`、`lnv_all_cpp_unity`、`lnv_amal_full`（MSVC）与 `lnv_amal_full_cpp`（MSVC 与 Clang）均构建通过；`platform.host.app_menu_validation_epoch_and_state`、`platform.host.outgoing_dnd_validation_lifecycle_and_cancel`、`conformance.platform.app_menu_native_contract`、`conformance.app.app_menu_focus_scoped_routing`、`conformance.app.system_prefs_auto_follow_and_opt_out` 全部通过。
- **WSL `Lunivect-CI`（`linux-gcc-release` + `linux-clang-asan`）**：0 警告 0 错误；`lnv_platform_tests`、`lnv_app_tests`、`lnv_all_cpp_unity` 构建通过；两个预设均通过 `app_menu_validation_epoch_and_state`（ASan 下开启 `detect_leaks=1` 零泄漏）、`app_menu_native_contract` 与 `app_menu_focus_scoped_routing`。
- **ABI 检查**：`python tools/checks/check_abi.py --check` 通过（`716/1017/238`）。
- **macOS `NSMenu`（构建、菜单跟踪、系统角色、快捷键去重、`QUIT` 抑制）**：**未在本机 macOS 上测试**，依赖 macOS CI 验证。
- **Android 真机**：未测试。
