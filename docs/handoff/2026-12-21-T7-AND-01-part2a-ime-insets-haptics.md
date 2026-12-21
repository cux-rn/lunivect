# 交接：T7-AND-01 Part 2a（Android IME、Insets、方向、触觉与移动端平台 API）

- **日期**：2026-12-21
- **分支**：`neon/T7-AND-01-part2a-ime-insets-haptics`（堆叠于 `#356` / `af79d3d6e`；当前等待审查的 PR 已满 6 个，仅本地提交，待空出名额且 `#356` 合并后开 PR）
- **依据**：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md`（Accepted，2026-12-20）

## 变更范围

1. **公共头文件（严格按 RFC-0025 签名，`@stability experimental`）**
   - `include/lunivect/core/event.h`（及 `src/core/event.c`）：新增 `LNV_EVENT_INSETS_CHANGED`（`0x212u`）、`LNV_EVENT_TEXT_REPLACE`（`0x304u`）、`LnvTextReplaceEventData`、`LNV_TEXT_INPUT_MAX_MIRROR_BYTES`（`4096u`）、`LnvTextInputKind`、`LnvTextInputAction`、`LnvTextInputConfig`、`lnv_text_input_config_default()`；`sizeof(LnvEvent)` 保持 **72 B**、`alignof == 8` 不变。
   - `include/lunivect/platform.h`：`LnvPlatformHostServices` 尾部追加 `set_text_input_ex`（`SIZE_1_0` 保持 48 B 不变）；`LnvPlatformCapsEx` 尾部追加 `multi_window`、`window_insets`、`haptics`、`orientation`、`back_intercept`；新增 `LnvWindowInsets`、`lnv_platform_window_get_insets`、`lnv_platform_window_set_text_input_ex`、`LnvScreenOrientation`、`lnv_platform_window_set_preferred_orientation`、`LnvHapticKind`、`lnv_platform_window_trigger_haptic`。
   - 重新生成 `docs/api/reference/`（`README.md`、`core.md`、`platform.md`）与 `metagen.py` 产物（`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`）。
2. **平台层与 `host`/`sdl3` 后端**
   - `src/platform/{platform_internal.h,platform.c,backend_host.c,backend_sdl3.c}`：接入 4 个新接口槽位、`LNV_EVENT_TEXT_REPLACE` 字符串池化与 Boundary A/B `text_input_epoch` 过期过滤、`lnv_platform_window_set_text_input_ex` 校验与回退、`close_window_ime_strict_`/`force_` 在宿主仅提供 `set_text_input_ex` 时的关闭回退、`host`/`sdl3` `caps_ex.multi_window = true`。
3. **Android 后端（`src/platform/backend_android.c`）**
   - 宿主可测纯 C 编解码与差异计算：`lnv_and_mutf8_to_utf8_`（处理 `0xC0 0x80` NUL 与 CESU-8 代理对）、`lnv_and_utf8_to_mutf8_`、`lnv_and_utf16_to_utf8_offset_`、`lnv_and_utf8_to_utf16_offset_`、`lnv_and_diff_mirror_`。
   - 焦点去重（`onResume`/`onPause` 对 `onWindowFocusChanged`）。
   - `onWindowInsetsChanged` 采集 `SYSTEM_BARS | DISPLAY_CUTOUT`、`IME`（含 `GameActivity_isSoftwareKeyboardVisible`）与 `SYSTEM_GESTURES`，并通过 `insets_emitted` 消除启动阶段重复的 `INSETS_CHANGED`。
   - `onConfigurationChanged` 更新 DPI 缩放与窗口尺寸。
   - `GameTextInput` IME 双向镜像：发出 `LNV_EVENT_TEXT_REPLACE`（同版本原样递增）与兼容旧应用的 `TEXT_EDITING`/`TEXT_INPUT`，并对 `(rep_s==rep_e && ins_len==0 && sel/comp 未变)` 的冗余回显去重。
   - JNI `setRequestedOrientation`、`VibrationEffect.createOneShot` 与初始化时缓存 `hasVibrator()`（使无振动马达设备准确报告 `caps_ex.haptics = false` 并返回 `LNV_ERR_UNSUPPORTED`）。
   - 修复一处重复 `#include`。
4. **测试与示例**
   - `tests/platform/test_platform_host.c`：新增 `platform.host.android_ime_codec_and_diff` 与 `platform.host.mobile_insets_text_input_ex_and_orientation`（含 `sizeof(LnvEvent) == 72u` 静态断言）。
   - `examples/android-hello/app/src/main/{AndroidManifest.xml,cpp/main.c}`：声明 `VIBRATE` 权限，打印 `CAPS_EX` / `INSETS_CHANGED` / `TEXT_REPLACE` / `TEXT_EDITING` / `TEXT_INPUT` 日志，并提供 `IME | HAPTIC | ORIENTATION` 三个触控测试按钮。
   - `examples/android-hello/app/build.gradle`：AGP 8.2.1 仅按 4 KiB zipalign 未压缩 `.so`，改为 `useLegacyPackaging = true` 以保证 `tools/android/check_16k_alignment.py` 通过（原生 `.so` 的 ELF `PT_LOAD` 仍按 16 KiB 对齐；待升至 AGP 8.5.1+ 时可切回 `false`）。

## 验证结果

- `python tools/checks/check_abi.py --check`：`ABI check passed: 716 baseline functions, 1017 baseline constants, 236 experimental types (0 back-references).`
- `win-msvc-debug` / `win-clang-debug`：`platform.host.` 30/30，`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_all_cpp_unity` 通过。
- WSL `linux-gcc-release` / `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`platform.host.` 30/30，0 泄漏/UB，`lnv_abi_layout_c`、`lnv_abi_layout_cpp`、`lnv_all_cpp_unity`（GCC）通过。
- `android-arm64-release`（NDK r30 / Clang 21.0.0）：`lunivect_platform`、`lunivect_android_entry`、`lunivect`、`lnv_platform_tests` 编译通过（0 警告）。
- `examples/android-hello` 离线 Debug APK 构建成功，`python tools/android/check_16k_alignment.py --require-abi arm64-v8a`：`PASS: 16 KB alignment verified (1 ELF image(s))`。
- Android 真机验证（均已卸载测试 APK，未修改任何系统设置）：
  - **Android 13 平板（API 33，Adreno 650，Vulkan 1.1 缺 dynamic rendering → AUTO 回退 GLES3）**：`CAPS_EX multi_window=0 window_insets=1 haptics=0 orientation=1 back_intercept=0`、`HAPTIC rc=-4`、启动单次 `INSETS_CHANGED`、软键盘弹出/收起 `ime_bottom=345.3`、`input text Hello` + `DEL` 无重复 `TEXT_REPLACE`（`rev=1`）、`ORIENTATION ori=2/1 rc=0`、焦点去重 `GAINED=1 → LOST=1 → GAINED=2`、前后台切换保留同一 GPU 设备指针。
  - **Android 16 手机（API 36，Adreno 750，Vulkan）**：`CAPS_EX multi_window=0 window_insets=1 haptics=1 orientation=1 back_intercept=0`、`HAPTIC rc=0`、启动单次 `INSETS_CHANGED`、软键盘弹出/收起 `ime_bottom=249.1`、`input text Hello` + `DEL` 无重复 `TEXT_REPLACE`（`rev=1`）、`ORIENTATION ori=2/1/0 rc=0`、焦点去重 `GAINED=1 → LOST=1 → GAINED=2`、前后台切换保留同一 GPU 设备指针。

## 未验证与后续

- **未在真机上测试行内组合（`composing_*`）**：两台测试机默认均为搜狗输入法，拼音保留在输入法自身候选栏内，不上报行内 `composing` 区间（仅宿主单元测试覆盖 `composing_*` 路径；按规范不切换系统输入法）。
- **未在真机上测试中文拼音 / 日文假名等软键盘手动组合输入**（当前仅用 `adb shell input text` 注入 ASCII 字符与退格；Part 2b 交接补充真机点按搜狗中文输入验证）。
- **未在 Mali / PowerVR GPU 上测试**（两台真机均为 Adreno）。
- **未在 `x86_64` Android 模拟器上运行**（仅 `arm64-v8a` 构建与真机验证）。
- `Part 2b`（后续提交）接通 `LnvUi` 安全区/软键盘自动避让、`LNV_EVENT_TEXT_REPLACE` 在 `TextField`/`TextArea` 的消费、`lnv_widget_set_text_input_ex`、`LNV_EVENT_BACK_REQUESTED` / `OnBackInvokedCallback` / `lnv_app_set_has_back_stack`（并将 `caps_ex.back_intercept` 设为 `true`）。
- 后续 `Part 3–6`：Android JNI `preferred_locales`/`system_prefs`、系统字体与断行、AAudio（`BITPERFECT` 返回 `LNV_ERR_UNSUPPORTED`）、Prefab AAR 与最小 Gradle 示例。
