# 交接：T7-AND-01 Part 3（Android 首选语言、系统偏好与主题变更事件）

- **日期**：2026-12-21
- **分支**：`neon/T7-AND-01-part3-locale-prefs`（堆叠于 `#362` / `228b66577`；当前待审 PR 5/6，预留名额给 KI-1000，先本地提交）
- **依据**：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md`（Accepted）、`docs/rfc/0026-desktop-platform-integration-and-inspect.md`（§6.1）

## 变更范围

1. **`src/platform/backend_android.c`**
   - 接入 `lnv_and_preferred_locales`（调用 `lnv_locale_android_jni_`）、`lnv_and_system_prefs`（调用 `lnv_system_prefs_android_jni_`）与 `lnv_and_system_theme`（读取 `system_prefs.theme`）。
   - 在 `LnvAndroidState_` 保存 `last_locales`（`LnvStrBuf`，销毁时释放）与 `last_prefs`/`has_last_prefs`；在 `lnv_platform_android_init_` 静默记录基线，在 `LNV_AND_MSG_CONFIG_` 与 `LNV_AND_MSG_RESUME_` 时重新采样并对比发出 `LNV_EVENT_LOCALE_CHANGED`、`LNV_EVENT_THEME_CHANGED`、`LNV_EVENT_SYSTEM_PREFS_CHANGED`。
   - `k_lnv_android_be_` 的 `preferred_locales`、`system_prefs` 槽位已接通。
2. **`examples/android-hello/app/src/main/cpp/main.c`**
   - 启动时打印 `LOCALES` / `SYSTEM_PREFS` / `SYSTEM_THEME`，事件回调打印 `LOCALE_CHANGED` / `THEME_CHANGED` / `SYSTEM_PREFS_CHANGED`。

## 验证结果

- NDK r30 `android-arm64-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`lunivect_platform`、`lunivect` 构建通过；`ctest --preset android-arm64-release -R '^shared\.exports$'` 1/1 通过。
- `examples/android-hello` 离线 Debug APK：`BUILD SUCCESSFUL`，`python tools/android/check_16k_alignment.py --require-abi arm64-v8a`：`PASS (1 ELF image(s))`。
- Android 真机验证（未改系统设置，均已卸载测试 APK）：
  - **Android 13 平板（API 33，Adreno 650，GLES3 回退）**：`LOCALES rc=0 count=1 first='zh-CN' dir=1`、`SYSTEM_PREFS rc=0 theme=1 sys_theme=1 known=0x3 hc=0 rm=0`。
  - **Android 16 手机（API 36，Adreno 750，Vulkan）**：`LOCALES rc=0 count=1 first='zh-CN' dir=1`、`SYSTEM_PREFS rc=0 theme=1 sys_theme=1 known=0x3 hc=0 rm=0`。

## 未验证与后续

- **未在真机上修改系统语言 / 深色模式 / 动画缩放 / 高对比度文字以触发运行时 `*_CHANGED` 事件**（不改测试机系统设置）；仅验证启动采样与代码路径。
- **未在 API 26–32 或 `x86_64` 模拟器上运行**（两台真机为 API 33 与 API 36）。
- **未在本机重新跑 `win-*` / WSL 宿主构建**（仅修改 `#if defined(LNV_PLATFORM_HAS_ANDROID)` 路径与 Android 示例）。
