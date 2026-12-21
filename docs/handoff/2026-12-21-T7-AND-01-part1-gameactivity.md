# T7-AND-01 Part 1 — Android GameActivity 平台骨架与生命周期（PR #356）

- 日期：2026-12-21
- 分支：`neon/T7-AND-01-part1-gameactivity`（已推送 PR #356，含 Android CI 链接修复 `5d3f84790`）
- 依据：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md`（Accepted，PR #324）
- **状态**：`in progress`（Part 1 骨架、示例 APK、Android 16 真机 Vulkan 与 Android 13 平板 `AUTO`→GLES3 回退均已实测通过；Part 2–6 待做）

## 1. 第三方依赖入库（`third_party/agdk/`）

未直接复用本机 Gradle 缓存中的 `games-activity:4.4.2` Prefab（其 `abi.json` 指向 NDK r23 与 `c++_shared`，不符合 RFC-0025 §10.1 的 NDK r30 + `c++_static` + 16 KB 对齐要求），改为从官方源按源码入库 20 个未修改的 Apache-2.0 文件：

- 上游：`https://android.googlesource.com/platform/frameworks/opt/gamesdk`
- Tag / Commit：`android-games-sdk-game-activity-release` / `abacb92361432e5c93a3f99729eb1247406cdbd5`（`game-activity 4.4.2` / `game-text-input 4.3.1`）
- 许可证：`Apache-2.0`（`third_party/agdk/LICENSE`）
- `tree_sha256`：`18de72934f6e71d3f9edf50393b6df38d101b41a5515c7e12875069ffe21d818`
- 说明：上游 `prefab-src` 中的符号链接已物化为普通文件，未改动源码内容；已登记 `third_party/MANIFEST.json` 并重新生成 `THIRD_PARTY_NOTICES.txt`。`python tools/deps/deps.py verify` 通过。

## 2. 主要改动

1. **构建与 16 KB 页对齐**
   - `cmake/LunivectAndroid.cmake`：追加 `add_link_options("-Wl,-z,max-page-size=16384")`。
   - `third_party/CMakeLists.txt`：新增 `LNV_PLATFORM_ANDROID`（Android 上默认 `ON`）与静态目标 `lnv_agdk`（不含 `android_native_app_glue.c`，`POSITION_INDEPENDENT_CODE ON`）。
   - `tools/android/check_16k_alignment.py` 与 `test_check_16k_alignment.py`：纯 Python 检查 ELF64 `PT_LOAD` 与 APK 内 `.so` zip 偏移按 `16384` 字节对齐（4/4 单测通过）。
2. **事件与公共头（未触碰 `LnvPlatformCapsEx` / `LnvPlatformHostServices` 以避开 #349–#352 冲突）**
   - `include/lunivect/core/event.h`、`src/core/event.c`：新增 RFC-0025 §2.2 事件（`LNV_EVENT_WILL_ENTER_BACKGROUND` `0x105`、`DID_ENTER_BACKGROUND` `0x106`、`WILL_ENTER_FOREGROUND` `0x107`、`DID_ENTER_FOREGROUND` `0x108`、`LOW_MEMORY` `0x109`、`SURFACE_CREATED` `0x210`、`SURFACE_DESTROYED` `0x211`）以及 `LnvMemoryPressureLevel` / `LnvLowMemoryEventData`（4 B）。
   - `include/lunivect/platform.h`：新增 `LNV_PLATFORM_BACKEND_ANDROID`（`3u`）。
   - `include/lunivect/platform_android.h`（`@stability experimental`，不泄露 `<jni.h>` / AGDK 头）：声明 `lnv_android_main`、`lnv_platform_android_attach_activity`、`lnv_platform_android_app_data_dir`。
3. **Android 平台后端与 App 生命周期**
   - `src/platform/backend_android.c`、`src/platform/backend_android_entry.c`、`src/platform/CMakeLists.txt`：
     - 直连 `GameActivityCallbacks` 与环形队列 `LnvAndroidBridge_`，队列溢出时先丢 `POINTER_MOVE`，再跳过带 `sync_seq != 0` 的同步屏障消息，避免生命周期销毁屏障被挤掉导致死锁。
     - `onNativeWindowDestroyed` 无条件等待交换链销毁确认；`onStop` 使用 `CLOCK_MONOTONIC` 等待最多 2000 ms（超时打 WARN 返回）；`onPause` 仅发 `FOCUS_LOST`（不进后台、不拆 Surface）。
     - 支持单窗口（第二窗口返回 `LNV_ERR_UNSUPPORTED`）、多点触控/鼠标/手写笔与按键映射、密度缩放与 `internalDataPath` 查询。
     - `lunivect_android_entry` 为独立静态库（仅在最终 App `.so` 导出 `GameActivity_onCreate`），`liblunivect.so` 仅导出声明了 `LNV_API` 的符号。
     - 非 Android 平台编译 `#else` 桩，`lnv_platform_create(..., LNV_PLATFORM_BACKEND_ANDROID, ...)` 与两个辅助函数均返回 `LNV_ERR_UNSUPPORTED`。
   - `src/app/app.c`：
     - 新增 `w->surface_lost`、`app->backgrounded` 与 `SURFACE_CREATED` / `SURFACE_DESTROYED` / `WILL/DID_ENTER_BACKGROUND/FOREGROUND` 处理，处理完同步确认 `lnv_platform_android_ack_sync_`。
     - **真机发现并修复缺陷 #1**：`lnv_android_main` 在 `GameActivity_onCreate` 期间运行，早于 `onNativeWindowCreated`。此前 `lnv_window_create` 把 `lnv_platform_window_native_surface` 返回的 `LNV_ERR_BUSY` 当成致命错误；现改为置 `w->surface_lost = true; w->blocked = true; w->dirty = false;` 并返回 `LNV_OK`，等待 `LNV_EVENT_SURFACE_CREATED` 懒创建交换链。
     - **真机发现并修复缺陷 #2**：`lnv_window_create` 在 `w->sc == NULL` 时此前硬编码 `LNV_GPU_FORMAT_BGRA8_UNORM`，而 Android Vulkan 表面仅支持 `RGBA8_UNORM`，导致每帧重试 `lnv_gpu_swapchain_create` 报 `Vulkan: the surface cannot present BGRA8_UNORM`。现改为保留 `desc->format`（含 `LNV_GPU_FORMAT_UNDEFINED` 自动选格式），并在 `lnv_app_render_` 创建交换链遇非 `DEVICE_LOST` 错误时置 `w->blocked = true` 防止忙等。
4. **示例 APK（`examples/android-hello/`）**
   - 离线 Gradle 8.9 + AGP 8.2.1 + NDK r30（`30.0.16248370`）+ CMake 4.1.2 + `useLegacyPackaging = false` + RFC-0025 §10.1 必选 `configChanges`。
   - 接入 `LnvLogSink`、心跳帧日志、双窗口 `LNV_ERR_UNSUPPORTED` 校验、触控/按键与生命周期日志。`local.properties`、`.gradle/`、`.cxx/`、`build/`、`*.apk` 均未入库。
5. **仓库工具与生成物同步**
   - `tests/CMakeLists.txt`：`shared.exports` 纳入 `include/lunivect/platform_android.h`。
   - `tests/cpp/all_unity.cpp`、`tools/amalgamate/amalgamate.py`：纳入 `backend_android.c`（及 `platform_android.h`）。
   - `tests/platform/test_platform_host.c`：新增 `platform.host.android_stubs_and_backend`。
   - `tools/checks/modules.json`：`platform` 增加 `"extra_targets": ["Lunivect::AndroidEntry"]`。
   - `tools/checks/check_repo.py`：`SKIP_DIRS` 增加 `".cxx"`、`".gradle"`。
   - 重新生成 `docs/api/reference/{README,core,platform}.md`、`schemas/api.schema.json`、`SKILL.md`、`llms-full.txt`。

## 3. 验证结果

### Android 构建与对齐
- `android-arm64-release` `liblunivect.so`：`shared.exports` **PASS**（0.19 s）；`check_16k_alignment.py` **PASS**（1 ELF image）。
- `examples/android-hello` 离线构建（`--offline assembleDebug`）：**BUILD SUCCESSFUL in 15s**；`check_16k_alignment.py --require-abi arm64-v8a app-debug.apk` **PASS**（1 ELF image）。

### Android 真机实测（不含任何序列号、机型名或系统截图）
- **设备 A（Android 13 / API 33，`arm64-v8a`，Adreno 650，Vulkan 1.1 缺 `VK_KHR_dynamic_rendering`）**：使用 Magisk root `pm install -r /data/local/tmp/lnv-test.apk` 安装、运行并卸载成功（`uninstall: Success`；未改动任何系统设置），基于提交 `5d3f84790` 重建的 `app-debug.apk` 实测 `AUTO`→GLES3 回退闭环：
  - `Android AUTO: Vulkan unavailable (LNV_ERR_UNSUPPORTED: ... 'Adreno (TM) 650' (Vulkan 1.1): below Vulkan 1.3 and without VK_KHR_dynamic_rendering); falling back to GLES3`
  - `GLES3 initialized: OpenGL ES (Qualcomm 3.2, renderer='Adreno (TM) 650', software=0)`
  - `BOOT backend=gles3 adapter=Adreno (TM) 650 api=33 data_dir_ok=1 data_len=38`
  - `SECOND_WINDOW_RC=-4 (expected -4 UNSUPPORTED)`
  - `SURFACE_CREATED count=1 dev=0xb400007260965638 size=2560x1600 scale=2.25`
  - 60 FPS 持续渲染（`HEARTBEAT frame=1` → `frame=300`），截图确认画面正常出图
  - 触控（`TOUCH type=down/up ptr=1 x=284.4 y=177.8 total=1`）正常送达并绘制触点标记方块
  - Pause（`FOCUS_LOST`）期间持续渲染（`frame=300` → `frame=360`）
  - Home 切后台：`SURFACE_DESTROYED count=1 dev=0xb400007260965638 no_surface_rc=-14`（`LNV_ERR_BUSY`）→ `LOW_MEMORY level=0 count=1` → `WILL_ENTER_BACKGROUND` / `DID_ENTER_BACKGROUND count=1`（后台零帧）
  - 重回前台：`WILL_ENTER_FOREGROUND` / `DID_ENTER_FOREGROUND count=1 dev=0xb400007260965638` → `SURFACE_CREATED count=2 dev=0xb400007260965638 size=2560x1600 scale=2.25`（**同一个 GPU 设备指针**）→ `HEARTBEAT frame=420` → `frame=660` + 重建后触控（`x=355.6 y=222.2 total=2`）正常，截图确认画面正常
  - 注：启动期观察到两处预期回退 `[error]` 日志（`lnv_platform_native_display: not supported by the android backend` 与 Vulkan 不可用探测），将单独开小 PR 降级。
- **设备 B（Android 16 / API 36，`arm64-v8a`，Adreno 750）**：安装、运行、卸载均成功（`uninstall=Success`），完整流式与 `logcat -d` 结果确认：
  - `BOOT backend=vulkan adapter=Adreno (TM) 750 api=36 data_dir_ok=1 data_len=38`
  - `SECOND_WINDOW_RC=-4 (expected -4 UNSUPPORTED)`
  - `SURFACE_CREATED count=1 dev=0xb400007e422baef8 size=2274x1080 scale=2.62`
  - 约 120 FPS 持续渲染（`HEARTBEAT frame=1` → `frame=240`；修复前后均有验证）
  - 触控（点击 + 滑动）与按键（`key=97 sc=4`）事件均正确送达
  - Pause（`FOCUS_LOST`）期间**不中断渲染**（`frame=300`、`frame=360` 继续输出，符合 RFC-0025 §3.2）
  - Home 切后台：`SURFACE_DESTROYED count=1 dev=0xb400007e422baef8 no_surface_rc=-14`（`LNV_ERR_BUSY`）→ `WILL_ENTER_BACKGROUND` / `DID_ENTER_BACKGROUND count=1`（后台零帧）→ `LOW_MEMORY level=0 count=1`
  - 重回前台：`WILL_ENTER_FOREGROUND` / `DID_ENTER_FOREGROUND count=1 dev=0xb400007e422baef8` → `SURFACE_CREATED count=2 dev=0xb400007e422baef8 size=2274x1080 scale=2.62`（**同一个 GPU 设备指针**）→ `HEARTBEAT frame=420` → `frame=840` + 重建后触控正常

### 桌面端回归与静态检查
- `win-msvc-debug`：ctest 8/8（`cpp.headers`、`platform.host`、`app.args`、`app.oom`、`amal.reproducible.*`）；`lnv_platform_tests` 49/49；`lnv_app_tests` 27/27；`lnv_amal_full` / `lnv_amal_full_cpp` / `lnv_all_cpp_unity` 编译通过。
- `win-clang-debug`：ctest 4/4（`cpp.headers`、`platform.host`、`app.args`、`app.oom`）；`lnv_platform_tests` 49/49；`lnv_app_tests` 27/27；`lnv_amal_full` / `lnv_amal_full_cpp` / `lnv_all_cpp_unity` 编译通过。
- WSL `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：ctest 9/9（含 `shared.exports`、`cpp.headers`、`platform.host`、`app.args`、`app.oom`、`amal.reproducible.*`）；`lnv_platform_tests` 49/49；`lnv_app_tests` 27/27。
- WSL `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：ctest 4/4（`cpp.headers`、`platform.host`、`app.args`、`app.oom`）；`platform.host` 25/25 无 ASan/UBSan/LSan 报错；`xvfb-run -a lnv_app_tests`（lavapipe）27/27 用例全部 `[ ok ]`（退出时仅报系统 `libX11` `X11_InitIM` 泄漏，CI 以 `-LE conformance` 跳过该整包）。
- `tools/amalgamate/amalgamate.py --profile full --check-reproducible`：两次输出 2515 文件完全一致。
- `tools/checks/check_abi.py --check`：716 baseline functions / 1017 baseline constants / 231 experimental types（0 back-references）。
- `tools/deps/deps.py verify`：通过。
- `tools/android/test_check_16k_alignment.py`：4/4 OK。
- `tools/checks/test_check_repo.py`：45/45 OK。
- `tools/checks/check_repo.py`：全部非着色器检查通过（本机未配置 `LNV_DXC`，仅 9 个 `win32` 着色器生成器提示缺 `dxc`）。

## 4. 已知未覆盖 / 待后续处理

1. **设备 A（Android 13 / Adreno 650）**：已通过 root `pm install -r` 补测完毕（见 §3，Vulkan 1.1 → GLES3 回退、渲染、前后台交换链重建与触摸均通过）。
2. **启动期日志噪声**：Android 上 `lnv_platform_native_display` 与 Vulkan 1.1→GLES3 探测均会记录一条 `LNV_ERR_UNSUPPORTED` 错误日志（不影响初始化），另开小 PR 统一降级。
3. **重复焦点事件**：`onResume`/`onPause` 与 `onWindowFocusChanged` 都会发出 `FOCUS_GAINED`/`FOCUS_LOST`（出现 `count=1`、`count=2`），可在 Part 2 按窗口焦点去重。
4. **未测试 ABI / GPU**：`x86_64` APK ABI 未构建；`armeabi-v7a` 不支持；Mali / PowerVR 真机未测试。
5. **后续拆分范围**：
   - Part 2：`GameTextInput` IME、屏幕方向、安全区 insets、触觉反馈、预测性返回。
   - Part 3：接入现有 `lnv_locale_android_jni_`（KI-297）与 `lnv_system_prefs_android_jni_`。
   - Part 4：系统字体与换行、音频/媒体、Prefab AAR 打包。
