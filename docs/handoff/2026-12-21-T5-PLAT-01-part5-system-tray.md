# 交接：T5-PLAT-01 第 5 部分 — 可选系统托盘（RFC-0026 §5）

- **日期**：2026-12-21
- **任务**：`T5-PLAT-01` 第 5 部分（叠在 `neon/T5-PLAT-01-part4b-system-prefs` `fc3539727` 之上）
- **分支**：`neon/T5-PLAT-01-part5-system-tray`（本地分支，待 PR #347 与前序本地分支合入后开 PR）
- **状态**：`in progress`（Windows 验证与 WSL 验证完成状态见下；**未在 macOS 上测试**，**未在带 AppIndicator/GTK3 的 Linux 桌面上测试**）

## 改动摘要

- 公共头与事件：
  - `include/lunivect/core/event.h` & `src/core/event.c`：新增 `LNV_EVENT_TRAY_ACTIVATED = 0x603u`（`"TRAY_ACTIVATED"`）与 `LnvTrayEventData { tray_id, item_id, checked }`。
  - `include/lunivect/platform.h`：声明 `LnvPlatformTray`、`LnvTrayItemKind`、硬上限（`DEPTH=8`、`ITEMS=256`、`LABEL=256B`、`TOOLTIP=256B`、`ICON_DIM=256`）、`LnvTrayMenuItem`、`LnvTrayDesc`、`lnv_tray_desc_default` 与 `lnv_platform_tray_{create,destroy,id,set_icon,set_tooltip,set_menu}`。
  - 重新生成 `docs/api/reference/`、`SKILL.md`、`llms-full.txt`、`schemas/api.schema.json`。
- 通用校验与镜像（`src/platform/tray.c`）：
  - `tooltip_utf8`（UTF-8、无控制字符、`<= 256B`）、`icon`（`1..256` RGBA8、溢出检查 `<= 256 KiB`）与整棵菜单树（深度 `<= 8`、总数 `<= 256`、全局唯一非零 `item_id`、非分隔符非空合法 UTF-8 无控制字符、分隔符无标签无子菜单、非子菜单禁止子项）全量预校验并深拷贝至 `platform->allocator` 镜像后才调后端；任何失败保持旧图标/旧提示/旧菜单原样不变。
  - `lnv_platform_tray_destroy` 移除该 `tray_id` 排队事件并释放镜像；`lnv_platform_destroy` 清理残留托盘并报告泄漏。
- 后端适配：
  - `host` 后端：`caps_ex.tray == false`，所有托盘接口返回 `LNV_ERR_UNSUPPORTED`。
  - `sdl3` 后端：封装 `SDL_tray.h`（`SDL_CreateSurface` 深拷贝 RGBA32 避免丢 `const`、`memcpy` 取 `SDL_TrayEntry *` 消除 `-Wcast-qual`、`SDL_RemoveTrayEntry` 逐个从尾部删除后刷新 `SDL_GetTrayEntries`）；Linux 按运行时 `dlopen` `libayatana-appindicator3.so.1` / `libappindicator3.so.1` 探测 `caps_ex.tray`；回调仅推送 `LNV_EVENT_TRAY_ACTIVATED`（`window_id = 0`）并 `lnv_platform_wake`，`CHECKBOX` 自动读取切换后状态；`set_menu` 后端失败时尽力按旧镜像恢复。
- 测试：
  - `tests/platform/test_platform_host.c`：`platform.host.tray_validation_atomic_and_lifecycle`（模拟后端覆盖深拷贝、非法/超限输入、跨子菜单重复 ID、深度 8/9、数量 256/257、后端失败原子保旧、销毁清排队事件、泄漏报告）。
  - `tests/conformance/platform/test_platform_sdl3.c`：`conformance.platform.tray_sdl3_lifecycle`（`!cx.tray` 时验证返回 `LNV_ERR_UNSUPPORTED`；`cx.tray` 时验证创建、菜单、模拟 `SDL_ClickTrayEntry` 复选框切换事件与清空/销毁零泄漏）。

## 验证与未测范围

- Windows：`win-msvc-debug` 与 `win-clang-debug`（LLVM 21.1.0）— 零警告通过（`platform.host.tray_validation_atomic_and_lifecycle`、`platform.host.caps_ex_and_window_metadata`、`conformance.platform.tray_sdl3_lifecycle`、`conformance.platform.multiwindow_metadata_and_mixed_dpi`、`lnv_all_cpp_unity`、`lnv_amal_full`）。
- Linux：WSL `linux-gcc-release` 与 `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`）— 零警告通过（`tray_validation_atomic_and_lifecycle` 在 `detect_leaks=1` 下零泄漏；`tray_sdl3_lifecycle` 在无 AppIndicator 环境下验证返回 `LNV_ERR_UNSUPPORTED`）。
- ABI 检查：`check_abi.py --check` 通过（716 baseline functions / 1017 baseline constants / 234 experimental types）。
- macOS：**未在 macOS 上测试**（待开 PR 后由 macOS CI 验证 `SDL_tray.m` 路径）。
- Linux 桌面托盘：**未在带真实 AppIndicator/GTK3 托盘宿主的 Linux 桌面上测试**（WSL Xvfb 无系统托盘宿主）。
