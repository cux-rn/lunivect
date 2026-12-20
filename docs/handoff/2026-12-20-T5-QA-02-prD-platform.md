# 2026-12-20 T5-QA-02 PR D：平台层与剪贴板审查修复

分支：`neon/T5-QA-02-platform-clipboard-fixes`（基于 `cab10c458`）
状态：implemented (untested on macOS / Wayland / Android)

## 变更范围与修复摘要

- **`35#1`、`35#9` / `KI-260` (`src/platform/backend_host.c`、`src/platform/platform_internal.h`)**：
  - `35#1`：导出并复用 `lnv_platform_scale_ok_` 与 `lnv_platform_scaled_px_`，校验非零 `host_scale` 合法性并返回 `LNV_ERR_INVALID_ARGUMENT`，防止浮点转有符号整数 UB。
  - `35#9`：`lnv_host_set_cursor` 仅在宿主回调返回 `LNV_OK` 后按 `wid` 重查存活窗口再更新 `cursor`。
- **`35#2`、`35#5`、`35#10` / `KI-261` (`src/platform/clipboard_win32.c`)**：
  - `35#2`：`CF_UNICODETEXT` 扫描上限限制为 `LNV_CLIPBOARD_MAX_BYTES + 1`；`CF_TEXT` 在 `MultiByteToWideChar` 测长后立即拦截 `(size_t)wlen > LNV_CLIPBOARD_MAX_BYTES`。
  - `35#5`：新增 `lnv_win32_clip_find_open_fmt_`（`EnumClipboardFormats` + `GetClipboardFormatNameA`），`has_format` 静默 `OpenClipboard`、`get_data`/`has_format` 查询未知 MIME 不再调用 `RegisterClipboardFormatA` 泄漏全局原子表。
  - `35#10`：`lnv_win32_clip_open_` 在失败后立即保存 `GetLastError()`，最后一次失败后跳过 `Sleep`。
- **`35#3`、`35#4` / `KI-262` (`src/platform/platform.c`、`src/platform/platform_internal.h`)**：
  - `35#3`：调用后端 `set_text_input(true)` 前预分配 `text_input_epoch` 并激活会话，失败时回滚先前状态（新开失败推进 epoch 阻断旧事件）。
  - `35#4`：增加 `deferred_ime_stop`/`ime_stopping` 并在 `lnv_platform_reap_deferred_windows_` 释放前补调后端停止 IME；补齐 `native_surface`、`is_maximized`、`is_always_on_top`、`display_id` 和 `show_file_dialog`（父窗检查）的 `deferred_destroy` 检查；补充 `lnv_platform_be_set_text_input_` 前置声明。
- **`35#6`、`35#7`、`35#8` / `KI-263` (`src/platform/platform.c`、`src/platform/backend_sdl3.c`、`include/lunivect/platform.h`、`docs/api/reference/platform.md`)**：
  - `35#6`（定案）：`lnv_platform_clipboard_set_data` 将 `text/plain` 与 `text/plain;charset=utf-8` 视为同一格式，内容逐字节相同则合并（规范化为 `text/plain;charset=utf-8`），内容不同返回 `LNV_ERR_INVALID_ARGUMENT`；精确重复 MIME（如两条 `text/plain` 或 `[text/plain, text/plain;charset=utf-8, text/plain]`）仍按全部原始项校验并返回 `LNV_ERR_INVALID_ARGUMENT`。同步更新 `platform.h` 与 API 参考。
  - `35#7`：按 `RFC-0026` §2.2 保留 `LNV_EVENT_WINDOW_MOVED` 的 DIP 语义，仅将向零截断改为 `lroundf` 对称舍入。
  - `35#8`：X11 下 `lnv_platform_window_set_icon(win, NULL, 0)` 通过 `dlopen("libX11.so.6", RTLD_NOLOAD | RTLD_LAZY)` 删除 `_NET_WM_ICON` 属性恢复默认图标。
- **测试增强 (`tests/platform/test_platform_host.c`、`tests/conformance/platform/win32_clip_iso_helper.c`、`tests/conformance/platform/test_platform_sdl3.c`)**：
  - 新增 `platform.host.batch3_prD_fixes` 覆盖 `35#1`、`35#3`、`35#4`、`35#6`（含三项重复拒绝）及 `35#9`。
  - `win32_clip_iso_helper.c` 新增 `35#5`（枚举 `0xC000..0xFFFF` 核验探测 64 个未知 MIME 零原子分配且序列号不变）和 `35#6`（真实剪贴板别名合并与冲突原子拒绝）。
  - `test_platform_sdl3.c` 新增 Linux X11 `35#8`（`XGetWindowProperty` 核验 `_NET_WM_ICON` 设置后存在、传 `NULL, 0` 后彻底移除）与 `35#6` 测试；并修复高 DPI 桌面下 `custom_chrome` 测试将窗口移离鼠标时硬编码 `500`/`400` 像素（150% 缩放下窗口宽 `600x450` px 导致鼠标仍在客户区内）的既有问题。

## 未改动项

- `KNOWN_ISSUES.md` 与 `HANDOFF.md`：按 `AGENTS.md` 未修改快照文件，已登记 `docs/known-issues/KI-260.md` 至 `KI-263.md`。
- `35#7` 未改动坐标单位（按 `RFC-0026` §2.2 与定案保留 DIP）。

## 验证结果

- **`win-msvc-debug` (Windows, 150% DPI)**：
  - `lnv_platform_tests platform.host.`：**21 tests, 0 failed**。
  - `lnv_platform_tests conformance.platform.`：**22 tests, 0 failed**（含 `win32_clip_iso_helper --suite-mime`）。
  - `lnv_all_cpp_unity`：编译零错误零警告。
- **`win-clang-debug` (Windows, LLVM 21)**：
  - `lnv_platform_tests platform.host.`：**21 tests, 0 failed**。
  - `lnv_platform_tests conformance.platform.`：**22 tests, 0 failed**。
  - `lnv_all_cpp_unity`：编译零错误零警告。
- **`linux-gcc-release` (WSL `Lunivect-CI`, `-DLNV_WARNINGS_AS_ERRORS=ON`)**：
  - `python3 tools/checks/check_repo.py`：通过。
  - `lnv_platform_tests platform.host.`：**21 tests, 0 failed**。
  - `xvfb-run` X11 `lnv_platform_tests conformance.platform.`：**22 tests, 0 failed**（含 `_NET_WM_ICON` 删除校验）。
  - `lnv_all_cpp_unity`：编译零错误零警告。
- **`linux-clang-asan` (WSL `Lunivect-CI`)**：
  - `lnv_platform_tests platform.host.`：**21 tests, 0 failed**（零泄漏）。
  - `xvfb-run` X11 `lnv_platform_tests conformance.platform.`：22 项测试主体全部 `[ ok ]`（进程退出阶段 LSan 报出 X11 `X11_InitIM` 外部 `<unknown module>` 泄漏；CI 亦仅在非 sanitizer 任务下运行 X11/Wayland conformance）。

## 未测试项

- 未在 macOS、Linux Wayland (Weston) 或 Android 上测试（交由 CI）。
