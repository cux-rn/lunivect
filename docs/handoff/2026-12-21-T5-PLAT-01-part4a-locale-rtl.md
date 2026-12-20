# 交接：T5-PLAT-01 Part 4a — Locale 列表、文字方向、变化事件与应用级镜像

- **日期**：2026-12-21
- **任务**：`T5-PLAT-01` Part 4a（第 028 轮第 4 项 / 第 024 轮第 4 项，依 `RFC-0026` §6.1–6.2）
- **分支**：`neon/T5-PLAT-01-part4-locale-rtl`（基于 `origin/main` `6b1ec82be`）
- **状态**：`in progress`（待审查：Windows 双预设、WSL `linux-gcc-release` / `linux-clang-asan`、`lnv_fuzz_locale_tag` 11s 冒烟、`check_abi.py --check` 与 `known_issues.py check` 均已通过）
- **声明**：未查看或复制外部 PR #312；`lnv_locale_text_direction` 从头实现。

## 已实现

- **Core 事件**：`include/lunivect/core/event.h`、`src/core/event.c` 新增 `LNV_EVENT_LOCALE_CHANGED = 0x104u`（`"LOCALE_CHANGED"`）。
- **Platform 公共 API 与 ABI 对齐**：
  - `include/lunivect/platform.h`：新增 `LNV_LOCALE_MAX_TAGS (64u)`、`LNV_LOCALE_MAX_BYTES (4096u)`、`LNV_LOCALE_TAG_MAX_LEN (256u)`、`LnvLocaleTextDirection`（`AUTO=0` / `LTR=1` / `RTL=2`，与 `text.h` 静态断言锁定一致）；按 `RFC-0026` §3.3 顺序在 `LnvPlatformHostServices` 尾部追加 `get_system_prefs` 与 `get_preferred_locales`（并定义 `LnvSystemPrefs` 与 `lnv_system_prefs_default()`，保留结构布局，暂不暴露未实现的 `lnv_platform_system_prefs`）；声明 `lnv_platform_preferred_locales`、`lnv_platform_default_text_direction` 与 `lnv_locale_text_direction`。
  - `src/platform/locale.c`：纯 C17/C++17 实现，零堆分配、不调用全局 locale / `ctype.h`、严格小于 256 字节的有界扫描；收录 **37 个 RTL 脚本**（原 22 个 + 2026-12-21 增补的 15 个 Unicode 16.0 R/AL 脚本及 `Aran`）与 16 个 RTL 主语言，严格执行脚本优先于主语言、遇单字母扩展子标签（`-u-`/`-x-` 等）停止。
  - `src/platform/platform.c`：公共校验、错误回滚（`out_nul_separated` 恢复原长度且 `*out_count = 0`）、64 条 / 4 KiB 硬上限、空项/超长项/未 NUL 结尾拒绝与 `host_cb_depth` 重入防护。
  - `src/platform/backend_host.c`：`caps_ex.system_locale` 与 `get_preferred_locales` 桥接。
  - `src/platform/backend_sdl3.c`：接入 `SDL_EVENT_LOCALE_CHANGED`、`caps_ex.system_locale = true`；针对 SDL3 3.4.22 多下划线丢脚本子标签缺陷（登记 `KI-297`），设置 `SDL_HINT_PREFERRED_LOCALES` 时直接按 CSV 做 BCP-47 规范化与去重，Windows 未设 hint 时直调 `GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, ...)` 保留完整脚本子标签（不修改 `third_party/SDL3`）。
  - `tests/cpp/all_unity.cpp`、`src/platform/CMakeLists.txt`：接入 `locale.c`。
- **App 应用级镜像**：
  - `include/lunivect/app.h`、`src/app/app.c`：`LnvAppDesc` 尾部追加 `LnvAppPrefsFlags prefs_flags`（仅定义 `LNV_APP_PREFS_FOLLOW_SYSTEM_RTL = 0x8u`，默认 `0` 关闭以免既有应用/Golden 意外翻转）；启用时在窗口创建及收到 `LNV_EVENT_LOCALE_CHANGED` 时（每事件仅查询一次）更新所有非浮动 UI 窗口根节点的 `LNV_PROP_DIRECTION`。
- **文档同步**：同一分支更新 `docs/rfc/0026-desktop-integration-and-inspect.md` §6.1 与 `DECISIONS.md`（2026-12-21 条目）。
- **Fuzz 目标**：新增 `tests/fuzz/fuzz_locale_tag.c` 及初始语料 `tests/fuzz/corpus/locale_tag/`，接入 `tests/CMakeLists.txt`、`.github/workflows/ci.yml`（注：合并时需审查者手动合并）与 `tools/fuzz/run_campaign.py`。

## 验证结果

- `win-msvc-debug` / `win-clang-debug`（LLVM 21.1.0）：`platform.host.locale_direction_and_preferred_locales`、`conformance.platform.preferred_locales_and_event`、`conformance.app.follow_system_rtl_and_locale_changed`、`lnv_all_cpp_unity`、`lnv_header_cpp` 均通过。
- WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：上述 5 项均通过（`1 tests, 0 failed`）。
- WSL `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：上述 3 个测试均输出 `[ ok ]`，零 ASan/UBSan 错误（`LnvTrackingAllocator` `live_bytes == 0`；X11 进程退出时 LSan 报 `libX11` 内部分配）。
- WSL `linux-clang-fuzz`：`lnv_fuzz_locale_tag` 运行 `11 s` / `3,030,456` 次（`275,496 exec/s`），零崩溃、零超时。
- 工具检查：`check_abi.py --check` 通过（`716 baseline functions, 1017 baseline constants, 230 experimental types`）；`known_issues.py check` 通过（235 条）；`api_reference.py` 与 `metagen.py` 已重新生成。

## 后续切片（尚未实现）

- `T5-PLAT-01` 其余项：对外 OS 级拖放、可选系统托盘、系统偏好查询（`lnv_platform_system_prefs` 与高对比度/减少动画/强调色自动联动）与 macOS 原生 `NSMenu`。
