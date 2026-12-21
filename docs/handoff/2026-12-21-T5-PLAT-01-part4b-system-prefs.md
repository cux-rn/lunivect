# 交接：T5-PLAT-01 第 4b 部分 — 系统外观与无障碍偏好跟随（RFC-0026 §6.1–6.2）

- **日期**：2026-12-21
- **任务**：`T5-PLAT-01` 第 4b 部分（叠在 `neon/T5-PLAT-01-ki297-native-bcp47-locales` `f5c609a8b` 之上）
- **分支**：`neon/T5-PLAT-01-part4b-system-prefs`（本地分支，待 PR #347 与 `ki297-locales` 合入后开 PR）
- **状态**：`in progress`（Windows MSVC/Clang-CL 与 Linux GCC/Clang/ASan 本地已验证；**未在 macOS 上测试**，**Android 的 `lnv_system_prefs_android_jni_` 已写好但未接入、未在真机/模拟器上测试**，**未在带真实 XDG Desktop Portal 守护进程的 Linux 桌面上测试**）

## 改动摘要

- 公共头与事件：
  - `include/lunivect/core/event.h` & `src/core/event.c`：新增 `LNV_EVENT_SYSTEM_PREFS_CHANGED = 0x103u`（`"SYSTEM_PREFS_CHANGED"`）。
  - `include/lunivect/platform.h`：声明 `lnv_platform_system_prefs(platform, out_prefs)`（按 `out_prefs->size` 截断写入，错误时保持 `*out_prefs` 不变，`host_cb_depth` 重入返回 `LNV_ERR_PRECONDITION`）。
  - `include/lunivect/app.h`：定义 `LNV_APP_PREFS_NO_AUTO_HIGH_CONTRAST (0x1u)`、`LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION (0x2u)`、`LNV_APP_PREFS_FOLLOW_SYSTEM_ACCENT (0x4u)`。
  - 重新生成 `docs/api/reference/`、`SKILL.md`、`llms-full.txt`、`schemas/api.schema.json`。
- 平台实现（`src/platform/`）：
  - `system_prefs.c`：纯转换与比较工具（ABGR/ARGB/sRGB double 钳制、忽略未知位比较、去重变更事件发射）。
  - `system_prefs_win32.c`：`SPI_GETHIGHCONTRAST`、`SPI_GETCLIENTAREAANIMATION`、`HKCU\Software\Microsoft\Windows\DWM\AccentColor`（回退 `DwmGetColorizationColor`），通过 `GetModuleHandleExW(FROM_ADDRESS | UNCHANGED_REFCOUNT)` 注册隐藏顶层 `WS_POPUP` 窗口类监听 `WM_SETTINGCHANGE` / `WM_DWMCOLORIZATIONCOLORCHANGED`（0 窗口也生效；headless 视频驱动跳过创建；销毁时调用 `UnregisterClassW` 防止 DLL 卸载重装后残留旧窗口过程）。
  - `system_prefs_cocoa.m`（`-fno-objc-arc`）：`NSWorkspace` 高对比度/减少动画与 `NSColor.controlAccentColor`（转 sRGB straight-alpha `a=255`），监听 `NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification` 与 `NSSystemColorsDidChangeNotification`；同步注册到 `tools/amalgamate/amalgamate.py` 与 `tests/amalgamation/CMakeLists.txt`。
  - `system_prefs_linux.c`：运行时 `dlopen("libdbus-1.so.3")`（零链接/零头文件依赖，禁用 `exit_on_disconnect`，不调 `dbus_shutdown`，`DBUS_SESSION_BUS_ADDRESS` 为空时直接跳过），查询 `org.freedesktop.appearance`（`contrast`/`color-scheme`/`accent-color`）与 `org.gnome.desktop.interface`（`enable-animations`），监听 `SettingChanged` 信号；缺失或无 Portal 时返回 `LNV_OK` 且 `known_mask = 0`。
  - `system_prefs_android.c`（`#if defined(__ANDROID__)`）：JNI 辅助函数 `lnv_system_prefs_android_jni_`（`animator_duration_scale`、`AccessibilityManager` 对比度尽力查询、`Configuration.uiMode` 夜间模式回退），C17/C++17 双兼容；**已写好但目前无任何调用者（未接入）**，待 `T7-AND-01` 接入并在两台测试机验证。
  - `backend_host.c`：`caps_ex.system_prefs` 按 `get_system_prefs != NULL` 报告，`host_cb_depth` 守卫回调。
  - `backend_sdl3.c`：`caps_ex.system_prefs = true`，`SDL_EVENT_SYSTEM_THEME_CHANGED` 与原生 dirty 标记均做快照去重后发射 `LNV_EVENT_SYSTEM_PREFS_CHANGED`。
- 应用联动（`src/app/app.c`）：
  - 默认开启：`user_theme == NULL` 时高对比度自动切 `LNV_BUILTIN_THEME_HIGH_CONTRAST`；无论是否指定 `user_theme`，减少动画自动同步到 `lnv_anim_driver_set_reduced_motion`（`NO_AUTO_*` 可关闭）。
  - 默认关闭：`FOLLOW_SYSTEM_ACCENT` 且 `user_theme == NULL && theme_options.accent.a == 0` 时跟随系统强调色；显式 `theme_options.accent` 优先。
- 测试：
  - `tests/platform/test_platform_host.c`：`platform.host.system_prefs_and_helpers`（颜色换算、相等性、去重发射、`caps_ex`、截断写入、错误不改输出、重入拦截、零泄漏）。
  - `tests/conformance/platform/test_platform_sdl3.c`：更新 `caps_ex.system_prefs` 断言并新增 `conformance.platform.system_prefs_smoke`。
  - `tests/app/test_app.c`：`conformance.app.system_prefs_auto_follow_and_opt_out`。

## 验证与未测范围

- Windows：`win-msvc-debug` 与 `win-clang-debug`（LLVM 21.1.0）— 全部新增单测与 `lnv_all_cpp_unity` 通过（Windows 上实测 `HIGH_CONTRAST_KNOWN | REDUCED_MOTION_KNOWN | ACCENT_COLOR_KNOWN` 全置位）。
- Linux：WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）全部通过；`linux-clang-asan` 下 `platform.host.system_prefs_and_helpers`、`conformance.platform.system_prefs_smoke`（`LnvTrackingAllocator` `live_count == 0`）均通过（`lnv_platform_tests` 退出时仅报告 Xvfb `libX11`/`X11_InitIM` 内部固有泄漏，无任何 `system_prefs` 泄漏）；Windows `win-clang-debug` `lnv_amal_full` 零警告编译链接通过（Linux `lnv_amal_full` 与 `conformance.app` ASan 因 WSL `/tmp` 回收未重跑，待开 PR 后由 CI 覆盖）。
- Android NDK r30（`30.0.16248370`）：`aarch64-linux-android24` 下 `src/platform/system_prefs_android.c` 以 `-Wall -Wextra -Werror` 通过 C17 与 C++17 编译；`lnv_system_prefs_android_jni_` **已写好但未接入**，**未在 Android 真机/模拟器上测试**（待 `T7-AND-01` 接入并在两台测试机切换动画缩放与高对比度验证收到 `LNV_EVENT_SYSTEM_PREFS_CHANGED`）。
- macOS：**未在 macOS 上测试**（待开 PR 后由 macOS CI 验证 `system_prefs_cocoa.m` 编译、amalgamation 与运行时行为）。
- Linux XDG Portal：**未在带真实 Portal 守护进程的桌面上测试**（WSL Xvfb 无 Portal，已验证无 Portal 时静默降级 `LNV_OK` / `known_mask = 0`）。
- 仓库检查：`check_abi.py --check` 通过（716/1017/230）；`check_repo.py` 除 9 个需要 `LNV_DXC`/`LNV_SPIRV_CROSS` 的着色器生成器外全部通过。
