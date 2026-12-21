# 交接：T5-PLAT-01 KI-297 — 全平台原生 BCP-47 首选语言查询

- **日期**：2026-12-21
- **任务**：`T5-PLAT-01` / `KI-297`（第 029 轮第 2 项，基于 PR #347 `7a1b0a3e6`）
- **分支**：`neon/T5-PLAT-01-ki297-native-bcp47-locales`（PR `#348`）
- **状态**：`in progress`（Windows、macOS/iOS、Linux 已改为原生 BCP-47 查询；Android 的 `lnv_locale_android_jni_` 已写好但**未接入**，待 `T7-AND-01` 接入并在真机验证前 KI-297 对 Android 仍为 open；**未在 macOS/iOS 上实机测试**，**未在 Android 真机上测试**）

## 改动摘要

- `src/platform/locale.c` / `src/platform/platform_internal.h`：新增内部纯转换函数（零全局 locale / `ctype.h`，C17/C++17 兼容，上限 64 条 / 4 KiB）：
  - `lnv_locale_posix_to_bcp47_`：去除 `.charset`，`_` 转 `-`，`@latin`→`Latn`、`@cyrillic`→`Cyrl`、`@devanagari`→`Deva`（其余 modifier 丢弃），`C`/`POSIX` 返回 `false`，已有脚本子标签不重复插入。
  - `lnv_locale_from_posix_env_`：按 `LANGUAGE`（仅在有效 `LC_ALL`/`LC_MESSAGES`/`LANG` 至少其一已设且非 `C`/`POSIX` 时生效；三者全未设或全空也按 `C` 处理）→ `LC_ALL` → `LC_MESSAGES` → `LANG` 解析，输出 `out_explicit_posix_c` 防止回退到错误读取 `LANG`/`LANGUAGE` 的 SDL3。
  - `lnv_locale_from_win32_multisz_`：解析 Windows `GetUserPreferredUILanguages(MUI_LANGUAGE_NAME)` 返回的 UTF-16LE multi-SZ，跳过非 ASCII 并安全处理无结尾 NUL。
  - `lnv_locale_from_bcp47_csv_` / `lnv_locale_append_unique_bcp47_`：共享的去重与 BCP-47 校验器（`preserve_case` 支持原样保留 Apple / Android 标签）。
  - `lnv_locale_android_jni_`（`#if defined(__ANDROID__)`）：API 24+ 调 `LocaleList.getDefault().toLanguageTags()`，失败回退 `Locale.getDefault().toLanguageTag()`（C/C++ 双兼容，清理局部引用与检查异常）；**当前无调用者（未接入）**，待 `T7-AND-01` 接入。
- `src/platform/backend_sdl3.c`：Windows（`GetUserPreferredUILanguages`）、macOS/iOS（`CFLocaleCopyPreferredLanguages()`）、Linux（`lnv_locale_from_posix_env_`）；SDL3 `SDL_GetPreferredLocales` 仅作最后回退；`SDL_HINT_PREFERRED_LOCALES` 仍优先走 CSV 直解析。
- `src/platform/CMakeLists.txt`：macOS 显式链接 `-framework CoreFoundation`。
- `tests/CMakeLists.txt` & `tests/fuzz/fuzz_locale_tag.c`：为 `locale_tag` 补充 `src/platform` 头路径，fuzz 覆盖 POSIX 单标签转换、环境变量列表与 BCP-47 CSV 解析器；新增 POSIX 种子语料。
- `tests/platform/test_platform_host.c`：新增 `platform.host.ki297_native_bcp47_converters`。
- `docs/known-issues/KI-297.md`：更新为全平台原生查询定案状态。

## 平台测试范围

- Windows：`win-msvc-debug` 与 `win-clang-debug`（LLVM 21.1.0）— 通过（`ki297_native_bcp47_converters`、`locale_direction_and_preferred_locales`、`preferred_locales_and_event`、`lnv_fuzz_locale_tag_replay` 16 输入、`lnv_all_cpp_unity`）。
- Linux：WSL `linux-gcc-release`、`linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`）— 通过；`linux-clang-fuzz` `lnv_fuzz_locale_tag` `11 s` / `1,731,530` 次（`157,411 exec/s`），零崩溃、零泄漏。
- Android NDK r30（`30.0.16248370`）：`aarch64-linux-android24` 下 `src/platform/locale.c` 以 `-Wall -Wextra -Werror` 通过 C17 与 C++17 编译；`lnv_locale_android_jni_` 尚未接入任何调用者，**未在 Android 真机上测试**（待 `T7-AND-01` 接入并在两台测试机上验证）。
- macOS / iOS：CI 已编译通过 `CFLocaleCopyPreferredLanguages()` 路径，**返回值未在 macOS/iOS 实机上测试**。
