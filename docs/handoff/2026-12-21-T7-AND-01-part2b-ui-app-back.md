# 交接：T7-AND-01 Part 2b（LnvUi 安全区与软键盘避让、文本镜像双向同步与预测性返回）

- **日期**：2026-12-21
- **分支**：`neon/T7-AND-01-part2b-ui-app-back`（已合入最新 `origin/main` `78034d4ba`）
- **依据**：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md`（Accepted，2026-12-20）

## 变更范围

1. **公共头文件（严格按 RFC-0025 签名，`@stability experimental`）**
   - `include/lunivect/core/event.h`（及 `src/core/event.c`）：新增 `LNV_EVENT_BACK_REQUESTED`（`0x10Au`）、`LnvBackPhase`、`LnvBackEdge`、`LnvBackEventData`（`u.back`，注释修正为 `/* 20 B, align 4 */`）；恢复 `LnvLowMemoryEventData` 的 `/* 4 B, align 4 */` 注释；保持 `sizeof(LnvEvent) == 72`。
   - `include/lunivect/platform.h`：新增 `lnv_platform_window_set_back_intercept`，并在 `lnv_platform_window_set_cursor` 上显式补标 `@stability stable`。
   - `include/lunivect/ui.h`：`LnvUiHostServices` 尾部追加 `set_text_input_ex`；新增 `lnv_widget_set_text_input_ex`、`LnvSafeAreaMode`、`LnvUiSafeInsets`、`lnv_ui_safe_insets_default`、`lnv_ui_set_safe_insets`、`lnv_ui_get_safe_insets`、`lnv_ui_set_safe_area_mode`。
   - `include/lunivect/app.h`：新增 `lnv_app_set_has_back_stack`。
   - 重新生成 `docs/api/reference/`（17 个文件）与 `metagen.py` 产物（55 个文件）。
2. **审查修改（PR #362 `issuecomment-7901840477`）**
   - **防双插**：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md` §5.2 明确“带镜像会话仅发 `LNV_EVENT_TEXT_REPLACE`，旧会话仅发 `TEXT_INPUT`/`TEXT_EDITING`”；`src/platform/backend_android.c` 按 `st->ime_mirror_mode` 互斥发送；`src/ui/ui_events.c` 叠加防护层，镜像会话活跃期间静默丢弃聚焦控件收到的 `TEXT_INPUT`/`TEXT_EDITING`（`KEY_DOWN` 照常）。
   - **仅更新光标矩形 vs 完整重同步**：`src/ui/widgets/{widget_text_field.c,widget_text_area.c}` 拆分 `lnv_wtf_update_ime_caret_only_` / `lnv_wta_update_ime_caret_only_`（沿用当前 `revision`，`mirror_utf8 = NULL`、`mirror_len = 0`）；`src/ui/ui_events.c` 在 `lnv_widget_set_text_input_ex` 保留既有镜像标志与输入配置，在 `lnv_uiev_resync_active_ime_rect_` 放行镜像会话的仅光标更新；`src/ui/ui_tree.c` 在 `need_layout == false` 分支且 `ime_pan_y` 变化时补调 `lnv_uiev_resync_active_ime_rect_`；`src/platform/backend_android.c` 在活跃会话且 `revision` 相同时仅更新 `st->ime_caret_dip`，不调 `GameTextInput_setState` 或重置 `EditorInfo`。
   - **文档补录**：`TECH_DEBT.md` 新增 `TD-026`（`examples/android-hello/app/build.gradle` `useLegacyPackaging = true`，待升级 AGP 8.5.1+ 切回 `false`）；`docs/handoff/2026-12-21-T7-AND-01-part2a-ime-insets-haptics.md` 注明两台设备默认为搜狗输入法，行内 `composing_*` 未在真机验证（不切换系统输入法）。
   - **注释**：恢复 `LnvLowMemoryEventData` 的 `/* 4 B, align 4 */`，修正 `LnvBackEventData` 为 `/* 20 B, align 4 */`。
3. **真机交互验收期间发现并修复的三个真实问题**
   - **JNI 类加载器**：原生 Lunivect pthread 经 `AttachCurrentThread` 调用 `(*env)->FindClass("org/lunivect/platform/LnvBackHelper")` 仅搜索系统 boot classloader，导致 `setIntercept` / `moveTaskToBack` 静默失效。改为通过 `Activity.getClassLoader().loadClass(...)` 解析并缓存全局引用（`lnv_and_destroy` 释放），仅 `RegisterNatives` 一次，失败打印告警日志。
   - **触摸时间戳基准**：`GameActivity.java:96` 传入的 `MotionEvent.getEventTime()` 为毫秒（`uptimeMillis`），而 `backend_android.c` 直接当纳秒写入 `ev.timestamp_ns`，导致 `ui_events.c` 的 `long_press_deadline_ns` 立即可过期并抑制 `LNV_UI_EVENT_CLICK`（`Button` 无法点击）。在 `lnv_and_cb_touch_` / `lnv_and_cb_key_` 统一使用 `lnv_time_now_ns()`。
   - **切回前台恢复 IME 镜像**：`src/ui/ui_events.c` 在 `LNV_EVENT_WINDOW_FOCUS_GAINED` 恢复 IME 时原调用旧接口（`rev=0`、空镜像），会把已有内容（如 `"你好"`）的镜像清空。改为在主视口镜像会话下调用 `lnv_wtf_resync_ime_` / `lnv_wta_resync_ime_` 重新下发真实镜像与版本号。
   - **桌面后端误启用镜像协议（macOS CI 回归修复）**：`src/app/app.c` 此前无条件挂载 `host.set_text_input_ex`，导致桌面 SDL3（`window_set_text_input_ex == NULL`）也被误切进镜像模式并丢弃 `TEXT_INPUT` / `TEXT_EDITING`。新增非 `LNV_API` 内部辅助函数 `lnv_platform_supports_text_input_ex_`（`platform.c` / `platform_internal.h`），`app.c` 仅在后端实际支持时挂载；`win-msvc-debug` 全量 `lnv_app_tests` 31/31、`win-clang-debug` 相关用例 + `ui.events.` 13/13 + `lnv_all_cpp_unity` 复测通过。
   - 另登记 **`docs/known-issues/KI-1001.md`**（open）：Android 16 手机（Vulkan）横屏 `win=2274x1080` 下，`src/gpu/vulkan/vulkan.c:2820` 设 `ci.preTransform = sc.currentTransform` 导致画面旋转 90° 且斜向错位（将在独立 GPU PR 中修复）。
4. **交互式 UI 示例（`examples/android-hello`）**
   - `HelloActivity.java` 支持 `--ez ui_mode true` 启动 `LnvUi` 演示模式（`wd.ui = true`，加载系统 `Roboto-Regular.ttf` 与 `NotoSansCJK-Regular.ttc`，不含任何入库字体）：顶部状态栏、`BackStack: OFF/ON` 切换按钮、`ComboBox`（4 项）、`ScrollView` 内嵌 `TextArea`、底部 `TextField`，并启用 `LNV_LOG_DEBUG` 输出 `android_ime set_state/caret_only` 与 `android_back set_intercept`。
5. **测试**
   - `tests/ui/test_ui_events.c`：
     - `ui.events.mobile_safe_insets_and_ime_pan`：验证 `ime_pan_y` 触发仅光标更新（`mirror_calls` 不变、`caret_only_calls` 递增、`revision` 不变、`caret_dip.y` 上移 > 100 DIP）。
     - `ui.events.mobile_soft_keyboard_mirror`：拆分 `mirror_calls` / `caret_only_calls`；验证 20 次同版本 `TEXT_REPLACE` 零镜像回显且 `caret_dip.x` 前进；模拟平台双发 `TEXT_REPLACE` + `TEXT_EDITING` + `TEXT_INPUT` 仅插入一次且 `revision` 不变；验证 `TextArea` 插入 `\n` 后 `caret_dip.y` 下移且重复 `TEXT_INPUT` 被丢弃。

## 验证结果

- `python tools/checks/check_abi.py --check`：`716 baseline functions, 1017 baseline constants, 245 experimental types (0 back-references)`。
- `win-msvc-debug` & `win-clang-debug`（LLVM 21.1.0）：`ui.events.` 13/13、`platform.host.` 30/30、`conformance.app.mobile_back_routing_ownership_lock` 1/1、`abi.layout`（C17 & C++17）、`lnv_all_cpp_unity` 通过。
- WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`ui.events.` 13/13、`platform.host.` 30/30、`conformance.app.mobile_back_routing_ownership_lock` 1/1、`abi.layout`（C17 & C++17）通过。
- WSL `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`ui.events.` 13/13（0 泄漏/UB）、`platform.host.` 30/30（0 泄漏/UB）、`abi.layout`（C17 & C++17）2/2 通过；`xvfb-run` 下 `conformance.app.mobile_back_routing_ownership_lock` 断言通过且 `lnv_tracking_allocator` `live_bytes == 0`（0 ASan/UBSan 错误；LSan 报出的 912 处均来自未插桩的 X11 `X11_InitIM`/`X11_GetGlobalContentScale` 共享库，CI 在 sanitizer 预设下本就跳过 `conformance` X11 用例）。
- `examples/android-hello` 离线 Debug APK（NDK r30）：`BUILD SUCCESSFUL`，`check_16k_alignment.py --require-abi arm64-v8a`：`PASS (1 ELF image(s))`。
- `android-arm64-release`（`shared.exports` 1/1）与全量 `android-arm64-debug`（444/444 目标）构建通过。
- **Android 双真机 `LnvUi` 交互验收**（均使用 `ACTION_MAIN + CATEGORY_LAUNCHER --ez ui_mode true` 启动，root `pm install`，未改系统设置或输入法，测完已卸载并删除临时 APK）：
  - **Android 13 平板（API 33，Adreno 650，GLES3 回退）**：
    - `BackStack: OFF` 点击切换为 `ON`（`UI_BACKSTACK enabled=1 rc=0`、`android_back set_intercept=1`）→ `KEYCODE_BACK` 收到 `UI_BACK phase=0 has_bs=1 consume=1 commits=1 consumed=1`，留在前台，PID 不变；切回 `OFF` 同步 `set_intercept=0`。
    - 打开 `ComboBox`（`Alpha/Beta/Gamma/Delta`）→ `set_intercept=1` → `KEYCODE_BACK` 仅关闭弹层（`set_intercept=0`），无 `FOCUS_LOST` / `DID_ENTER_BACKGROUND`。
    - 底部 `TextField` 获焦后软键盘弹起（`ime_bottom=345.3`），`hit_tf_bot_y` 由 `675.1` 上移至 `355.1`（`android_ime caret_only rev=2 rect=(25.0,319.7)`，未重调 `set_state`）；搜狗中文点按 `n-i-h-a-o` + 空格，`UI_TF len=6 text='你好'` 仅出现一次（零 `TEXT_INPUT`/`TEXT_EDITING`）；退格两次（`'你'` → `''`）再输入 `"你好"` 零丢字/零重复，全部仅走 `caret_only`。
    - `ScrollView` 内 `TextArea` 连续多行输入（含换行）：`sv` 滚动 `off=0.0 → 49.2`，光标始终位于键盘上方（`rect.y=333..335`），每次仅走 `caret_only`。
    - 无弹层、`has_back_stack == false` 按 `KEYCODE_BACK` 进入后台（`DID_ENTER_BACKGROUND count=1`），PID 不变；切回前台后 `boot=1`、`"你好"` 保留，且 `FOCUS_GAINED` 恢复 `android_ime set_state rev=4 len=6 sel=[6,6]`（不再被 `rev=0` 清空）。
  - **Android 16 手机（API 36，Adreno 750，Vulkan）**：
    - `BackStack: OFF` 点击切换为 `ON` → `KEYCODE_BACK` 收到 `UI_BACK phase=1`（start）及 `phase=0 consume=1`（commit），留在前台，PID 不变（重复 `phase=0` 已在下述审查跟进中修复）。
    - 打开 `ComboBox` → `set_intercept=1` → `KEYCODE_BACK` 仅关闭弹层（`set_intercept=0`）。
    - 底部 `TextField` 获焦后软键盘弹起（`ime_bottom=249.1`），`hit_tf_bot_y` 由 `375.4` 上移至 `151.4`（`caret_only`，未重调 `set_state`）；输入 `Hello`、退格、补 `o` 得到 `'Hello'`（零 `TEXT_INPUT`/`TEXT_EDITING`）；收起键盘后恢复 `375.4`。
    - `MAIN+LAUNCHER` 启动下无弹层、`has_back_stack == false` 按 `KEYCODE_BACK` 退至后台（`SURFACE_DESTROYED`，PID 不变，未触发 `TERMINATING`）；非 `MAIN+LAUNCHER` 的 `am start -n` 启动下 API 36 默认行为会销毁 Activity。
    - 横屏画面受 `KI-1001`（Vulkan `preTransform`）影响旋转 90° 错位，已单独登记，不影响上述逻辑与日志核验。

## 审查跟进（2026-12-21：API 33+ 双 `LNV_BACK_COMMIT` 修复）

- **根因**：`lnv_and_cb_key_` 此前未区分 API 33+ `OnBackInvokedCallback` 是否已成功注册，只要 `back_intercept == true`，`KEYCODE_BACK` 抬起时就推一次 `LNV_BACK_COMMIT`，而 `LnvBackHelper` 的回调又通过 `nativeOnBack` 推一次，导致 Android 16 上一次返回触发两次 `phase=0`。
- **修复**：
  - `src/platform/android/java/org/lunivect/platform/LnvBackHelper.java`：新增 `nativeOnBackCallbackState(long bridgeId, boolean registered)`；在 `registerOnBackInvokedCallback` 成功后上报 `true`，在注销、`isDestroyed()`、`disp == null` 或注册抛异常时上报 `false`。
  - `src/platform/backend_android.c` & `src/platform/platform_internal.h`：新增 `LnvAndroidBridge_::back_cb_registered`、`lnv_and_back_native_on_cb_state_`（`RegisterNatives` 注册 2 个方法）与纯 C 判定辅助 `lnv_and_should_emit_key_back_commit_(back_intercept, back_cb_registered, is_down)`。API 33+ 回调已注册时仍消费 `KEYCODE_BACK`（返回 `true`）但不再推送消息；API 26–32 或注册失败时回退由按键抬起推送一次 `LNV_BACK_COMMIT`。
  - `tests/platform/test_platform_host.c`：扩充纯 C 辅助测试，覆盖全部标志组合及“回调已注册 + `KEYCODE_BACK` 按下/抬起仅 1 条 COMMIT”与“回退路径仅 1 条 COMMIT”。
- **验证结果**：
  - `win-msvc-debug` 与 `win-clang-debug`：`lnv_platform_tests platform.host.` **33/33 通过**，`lnv_all_cpp_unity` 编译通过。
  - `examples/android-hello` 离线 Debug APK（Gradle 输出外置 `D:\LnvBuild\neon\and-p2b\`）：`BUILD SUCCESSFUL in 34s`，`check_16k_alignment.py --require-abi arm64-v8a` 通过（1 个 ELF 镜像）。
  - 双真机复测（`adb shell input keyevent KEYCODE_BACK`，`MAIN+LAUNCHER --ez ui_mode true`，测完均已卸载并删除临时 APK）：
    - **Android 16 手机（API 36）**：`BackStack ON` 连续两次 `KEYCODE_BACK` 均严格收到 **1 次 `phase=0`**（`commits=1 consumed=1`）；打开 `ComboBox` 后按返回由 UI 内部消费关弹层（应用 `phase=0` 为 `0`，未退后台）；备注：`BackStack OFF`（`set_intercept=0` 注销回调）后本次在 `MAIN+LAUNCHER` 启动下亦观察到系统先触发 `SURFACE_DESTROYED` / `DID_ENTER_BACKGROUND` 再触发 `TERMINATING`（OS 默认退出根 Activity，未擅自改动 `app.c` 的 `want` 规则，已在 PR 评论如实说明）。
    - **Android 13 平板（API 33）**：`BackStack ON` 连续两次 `KEYCODE_BACK` 均严格收到 **1 次 `phase=0`**；打开 `ComboBox` 后按返回仅关弹层（应用 `phase=0` 为 `0`，`bg=0`）；`BackStack OFF` 按返回进入后台（`pid` 保留，`bg=True`，`term=False`）。

## 审查跟进（2026-12-21：`42#10` `TextArea` 大文档镜像截断丢字与 `42#17` 软键盘动作键）

- **问题 1（`KI-1003` / `42#10`）**：
  - `src/platform/platform_internal.h`、`src/platform/backend_android.c`：接收缓冲扩大为 `LNV_AND_IME_RECV_MAX_BYTES_ = 2 * LNV_TEXT_INPUT_MAX_MIRROR_BYTES`（`8192`），`LNV_AND_IME_MAX_MUTF8_BYTES_` 扩大为 `16384`（容纳 4 字节 UTF-8 在 CESU-8 下的 1.5x 膨胀）；新增不截断转换 `lnv_and_mutf8_to_utf8_checked_` 与 `lnv_and_ime_mirror_diff_checked_`，`LnvAndMsg_::ime_truncated` 标记回调超限，任一超限均丢弃该次编辑并调用 `lnv_and_reset_ime_to_mirror_`（`set_text_input_state`）复位 Java 端镜像，绝不把截断当成删除。
  - `src/ui/widgets/widget_text_area.c`：镜像窗口目标上限降至 `3/4 * LNV_TEXT_INPUT_MAX_MIRROR_BYTES`（`3072` 字节）；非组合状态下镜像增长到 `>= 4096` 字节时重新滑窗。
- **问题 2（`KI-1004` / `42#17`）**：
  - `src/platform/backend_android.c`、`src/platform/platform_internal.h`：新增纯 C `lnv_and_compute_ime_editor_info_`，把 `LnvTextInputAction` / `LNV_TEXT_INPUT_SEARCH` 映射的 `IME_ACTION_*` 并入 `EditorInfo.imeOptions & IME_MASK_ACTION`（`0xFF`），并在光标-only 提前返回之前检查 `itype`/`action_id`/`opts` 变更，仅在发生变化时下发。
  - `src/platform/backend_android_entry.c`：`lnv_agdk_set_ime_editor_info_` 在 `GameActivity_setImeEditorInfo` 后调用 `GameActivity_restartInput`（不修改 `LnvAndroidAgdkOps` ABI）。
- **测试与演示**：
  - `tests/platform/test_platform_host.c`：补充 4096B 镜像中间插入 1/2/3 字节字符、末尾 3 字节 `'中'` 完整保留、超限/截断拒绝，以及 `SEARCH`/`DONE`/`NEXT`/`SEND`/`GO`/`MULTILINE` 的 `imeOptions & 0xFF` 校验。
  - `tests/ui/test_ui_events.c`：补充 5200B `TextArea` 镜像 `<= 3072B` 与中间插入后长度 `5200 -> 5203` 校验。
  - `examples/android-hello`：新增 `--ez long_text true`（5200B `TextArea`，光标 2600；该模式下将顶部占位 `spacer` 缩为 `8` DIP 避免横屏裁出 `ScrollView`）与 `--ez search_ime true`（`LNV_TEXT_INPUT_SEARCH` + `LNV_TEXT_ACTION_SEARCH`）演示入口。
- **验证结果**：
  - `win-msvc-debug` & `win-clang-debug`：`platform.host.` **33/33 通过**，`ui.events.` **13/13 通过**，`lnv_all_cpp_unity` 编译通过。
  - `examples/android-hello` 离线 Debug APK（NDK r30）：`BUILD SUCCESSFUL in 4s`，`check_16k_alignment.py --require-abi arm64-v8a`：`PASS: 16 KB alignment verified (1 ELF image(s))`。
  - **Android 双真机复测**（root `pm install`，测完已卸载并删除临时 APK，未改系统设置/输入法）：
    - **Android 16 手机（API 36，横屏 `2274x1080`）**：`5200B TextArea` 经 `adb shell input text` 逐字输入 `a`–`e`，`UI_TA len=` 严格递增 `5200 -> [5201, 5202, 5203, 5204, 5205]`；`search_ime` 模式下 `dumpsys input_method` 确认 `org.lunivect.hello` 的 `imeOptions=0x10000003`（`IME_ACTION_SEARCH = 3`）。
    - **Android 13 平板（API 33，`2560x1600`）**：`5200B TextArea` 逐字输入 `a`–`e`，`UI_TA len=` 严格递增 `5200 -> [5201, 5202, 5203, 5204, 5205]`；`search_ime` 模式下 `dumpsys input_method` 确认 `org.lunivect.hello` 的 `imeOptions=0x10000003`（`IME_ACTION_SEARCH = 3`）。
    - 备注：`42#17` 真机验证通过 `dumpsys input_method` 的 `EditorInfo.imeOptions` 位确认（未截图目视软键盘回车图标）。

## 未验证与后续

- **未在真机上手动测试预测性返回滑动动画与取消手势**。
- **未在真机上测试行内组合（`composing_*`）**（两台设备默认为搜狗输入法，拼音保留在候选栏；仅宿主单测覆盖）。
- **未在真机上复核手机 `TextArea` 滚动截图**（受 `KI-1001` 横屏 Vulkan 旋转影响，手机端 `TextArea` 多行滚动仅通过平板验证）。
- **未在 Mali / PowerVR GPU 或 `x86_64` 模拟器上运行**。
- 后续独立 GPU PR 修复 `KI-1001`（Vulkan `preTransform`）。
