# 交接：T7-AND-01 Part 2b（LnvUi 安全区与软键盘避让、文本镜像双向同步与预测性返回）

- **日期**：2026-12-21
- **分支**：`neon/T7-AND-01-part2b-ui-app-back`（堆叠于 `#361`）
- **依据**：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md`（Accepted，2026-12-20）

## 变更范围

1. **公共头文件（严格按 RFC-0025 签名，`@stability experimental`）**
   - `include/lunivect/core/event.h`（及 `src/core/event.c`）：新增 `LNV_EVENT_BACK_REQUESTED`（`0x10Au`）、`LnvBackPhase`、`LnvBackEdge`、`LnvBackEventData`（`u.back`）；保持 `sizeof(LnvEvent) == 72`。
   - `include/lunivect/platform.h`：新增 `lnv_platform_window_set_back_intercept`，并在 `lnv_platform_window_set_cursor` 上显式补标 `@stability stable` 以防生成器继承上方 `experimental`。
   - `include/lunivect/ui.h`：`LnvUiHostServices` 尾部追加 `set_text_input_ex`；新增 `lnv_widget_set_text_input_ex`、`LnvSafeAreaMode`、`LnvUiSafeInsets`、`lnv_ui_safe_insets_default`、`lnv_ui_set_safe_insets`、`lnv_ui_get_safe_insets`、`lnv_ui_set_safe_area_mode`。
   - `include/lunivect/app.h`：新增 `lnv_app_set_has_back_stack`。
   - 重新生成 `docs/api/reference/`（17 个文件）与 `metagen.py` 产物（55 个文件：`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`）。
2. **Android 与平台层返回拦截**
   - 新增 `src/platform/android/java/org/lunivect/platform/LnvBackHelper.java`：API 34+ `OnBackAnimationCallback` / API 33 `OnBackInvokedCallback` 及 `moveTaskToBack(true)`（经 `Activity.runOnUiThread` 与 `WeakHashMap<Activity, Object>` 调用）。
   - `src/platform/{platform_internal.h,platform.c,backend_host.c,backend_sdl3.c,backend_android.c}`：接入 `window_set_back_intercept` 与 `window_minimize`（`moveTaskToBack`）；使用带代次校验的全局注册表防止 `onDestroy` 后的迟到 JNI `nativeOnBack` 悬垂访问；`nativeOnBack` 改为 `static` + `RegisterNatives` 动态注册以避免污染 `liblunivect.so` 导出表；API 26–32 回退为 `AKEYCODE_BACK` 的 `ACTION_UP`；`caps_ex.back_intercept = true`。
   - `examples/android-hello/app/{build.gradle,src/main/AndroidManifest.xml}`：加入 `src/platform/android/java` 源目录与 `android:enableOnBackInvokedCallback="true"`。
3. **UI 安全区、软键盘避让与双向镜像同步**
   - `src/ui/{ui_internal.h,ui_tree.c,ui_layout.c,ui_popup.c,ui_draw.c,ui_events.c}`：
     - `LNV_SAFE_AREA_AUTO` 下根容器内容按安全区缩进（根背景仍全屏绘制）；`MANUAL` 下根内容保持全视口。
     - 两种模式下主视口弹层均限制在安全区与软键盘上方，并随 `ime_pan_y` 同步偏移。
     - `lnv_ui_apply_ime_avoidance_` 优先滚动最近可纵向滚动的 `ScrollView` 祖先（临时增加 `ime_scroll_pad_bottom`，收起软键盘时将 `LNV_PROP_SCROLL_OFFSET` 夹回 `base_max_y`），否则回退到根级 `ime_pan_y`（`ui_draw.c` 变换、`ui_events.c` 命中测试与 `set_text_input*` 共享）。
     - `LNV_EVENT_TEXT_REPLACE` 支持字符串池化与 Boundary A/B `text_input_epoch` 校验；`lnv_ui_viewport_set_ime_state_ex_` 转发至 `host.set_text_input_ex` 或回退旧接口。
     - 新增内部钩子 `lnv_ui_has_open_popup_for_app_` 与 `lnv_ui_close_top_popup_for_app_`。
   - `src/ui/widgets/{widget_text_edit_common.h,widget_text_edit_common.c,widget_text_field.c,widget_text_area.c}`：
     - `lnv_te_build_mirror_utf8_` 按字素边界截断在 `<= 4096 B`（密码模式严格 1 个 Unicode 码点对应 1 字节 `'*'`）；`TextArea` 仅栈拷贝 `<= 4096 B` 窗口，无堆分配。
     - 同版本 `TEXT_REPLACE` 原地应用且不递增版本/不回显；版本分叉则丢弃过期替换。
4. **App 层集成与返回手势归属锁**
   - `src/app/app.c`：接入 `host.set_text_input_ex`、以 `cx.multi_window` 门控 `host.create_floating_window`、同步 `LNV_EVENT_INSETS_CHANGED` 到 `lnv_ui_set_safe_insets`，实现 `lnv_app_set_has_back_stack` 与 `LNV_EVENT_BACK_REQUESTED` 手势归属锁（回调后重查窗口指针，未消费的 `COMMIT` 调 `lnv_platform_window_minimize`）。
5. **测试**
   - `tests/ui/test_ui_events.c`：新增 `ui.events.mobile_safe_insets_and_ime_pan`、`ui.events.mobile_soft_keyboard_mirror`。
   - `tests/app/test_app.c`：新增 `conformance.app.mobile_back_routing_ownership_lock`（已注册 `LNV_WIDGETS_BASIC`）。

## 验证结果

- `python tools/checks/check_abi.py --check`：`716 baseline functions, 1017 baseline constants, 245 experimental types (0 back-references)`。
- `win-msvc-debug` 与 `win-clang-debug`：`platform.host.` 30/30、`ui.events.` 13/13、`conformance.app.mobile_back_routing_ownership_lock` 1/1、`abi.layout`（C17 & C++17）、`lnv_all_cpp_unity` 通过。
- WSL `linux-gcc-release` 与 `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`platform.host.` 30/30、`ui.events.` 13/13、`conformance.app.mobile_back_routing_ownership_lock` 1/1、`abi.layout`（C17 & C++17）通过（0 泄漏/UB）。
- 完整 `android-arm64-release` 与 `android-arm64-debug`（NDK r30 / `-DLNV_WARNINGS_AS_ERRORS=ON`）：构建通过；`ctest --preset android-arm64-release -R '^shared\.exports$'` 1/1 通过。
- `examples/android-hello` 离线 Debug APK：`BUILD SUCCESSFUL`，`python tools/android/check_16k_alignment.py --require-abi arm64-v8a`：`PASS (1 ELF image(s))`。
- Android 真机冒烟验证（未改系统设置，均已卸载测试 APK）：
  - **Android 13 平板（API 33，Adreno 650，Vulkan 1.1 → GLES3 回退）**：`CAPS_EX multi_window=0 window_insets=1 haptics=0 orientation=1 back_intercept=1`、`FOCUS_GAINED count=1`、`INSETS_CHANGED count=1`、`SURFACE_CREATED count=1`。
  - **Android 16 手机（API 36，Adreno 750，Vulkan）**：`CAPS_EX multi_window=0 window_insets=1 haptics=1 orientation=1 back_intercept=1`、`FOCUS_GAINED count=1`、`INSETS_CHANGED count=1`、`SURFACE_CREATED count=1`。

## 未验证与后续

- **未在真机上测试中文 / 日文等软键盘手动组合输入**。
- **未在真机上人工操作验证预测性返回滑动动画与取消手势**（当前已通过 App 层单元测试与真机 `back_intercept=1` 冒烟验证）。
- **未在 Mali / PowerVR GPU 上测试**。
- **未在 `x86_64` Android 模拟器上运行**。
- 后续 `Part 3–6`：接入 `lnv_locale_android_jni_` 与 `lnv_system_prefs_android_jni_`、Android 系统字体与断行、AAudio 后端、Prefab AAR 打包与最小 Gradle 示例。
