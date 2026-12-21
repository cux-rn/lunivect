# 交接：T7-AND-01 Part 6 — Android 双 ABI Prefab v2 AAR 打包器

- **日期**：2026-12-21
- **分支**：`neon/T7-AND-01-part6-prefab-aar`（已合并 `origin/neon/T7-AND-01-part2b-ui-app-back` `#362` 以包含 `LnvBackHelper.java`）
- **依据**：`docs/rfc/0025-mobile-platform-gestures-and-a11y.md` §10.1 第 6 项（Accepted）
- **状态**：`implemented (dual-ABI cross-build, deterministic AAR, 16 KB gate, offline Gradle consumer & dual-device verified; x86_64 emulator untested)`

## 1. 改动范围

- **公共入口桥接（`@stability experimental`，待架构确认）**：
  - `include/lunivect/platform_android.h`：新增 `LnvAndroidAgdkOps`（首字段 `uint32_t size`）与 `LNV_API LnvResult lnv_platform_android_entry_start(...)`，供独立静态库 `lunivect_android_entry` 跨 `liblunivect.so` 边界注册 AGDK 回调表并启动原生线程，同时保持 `liblunivect.so` 严格只导出 `LNV_API` 符号（无 `<jni.h>` / `<game-activity/GameActivity.h>` 泄漏）。
  - `src/platform/platform_internal.h`、`src/platform/backend_android.c`、`src/platform/backend_android_entry.c`：移除原未导出的内部符号 `LnvAndroidAgdkOps_` / `lnv_android_register_agdk_ops_` / `lnv_android_entry_on_create_`，改用 `lnv_platform_android_entry_start`；在 `pthread_create` 失败时清理注册表项、`activity->callbacks`、`activity->instance` 与桥接内存后返回 `LNV_ERR_IO`；非 Android 平台返回 `LNV_ERR_UNSUPPORTED`。
- **文档与规范同步**：
  - `docs/rfc/0025-mobile-platform-gestures-and-a11y.md` §10.1 第 6 项：记录 `AndroidManifest.xml` 包名 `org.lunivect.sdk`、Prefab 包名 `lunivect`、`classes.jar` 内容、第二 Prefab 模块 `lunivect_android_entry`，以及新增的 `LnvAndroidAgdkOps` / `lnv_platform_android_entry_start`（标注待 PR #366 审查确认）。
  - `tools/metagen/skill_rules.md`（并重新生成 `SKILL.md`、`llms-full.txt`、`schemas/api.schema.json`、`docs/api/reference/`）：明确消费本 AAR 时**不得**再添加 `androidx.games:games-activity`，并注明 `LANGUAGES C CXX` / `LINKER_LANGUAGE CXX` 与 `-Wl,-u,GameActivity_onCreate` / `-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode` 链接要求。
- **`tools/android/package_aar.py`**：
  - 离线调用 `javac -source 11 -target 11` 编译锁定版本 AGDK（`abacb923`）的 `com.google.androidgamesdk.GameActivity`、`com.google.androidgamesdk.gametextinput.*`（`GameTextInput`、`InputConnection`、`Listener`、`Settings`、`State`）以及 `org.lunivect.platform.LnvBackHelper` 打入 `classes.jar`，逐个校验 `.class` 魔数与字节码版本 `<= 55`（Java 11）。
  - 新增第二 Prefab 模块 `prefab/modules/lunivect_android_entry/`（`static: true`、`stl: "c++_static"`、`export_libraries: [":lunivect", "-landroid", "-llog"]`），使用 `llvm-ar rcsD` 确定性合并 `liblunivect_android_entry.a` 与 `liblnv_agdk.a`（双 ABI `arm64-v8a` / `x86_64`）。
  - 保留第一 Prefab 模块 `prefab/modules/lunivect/`（`static: false`、`stl: "none"`）与公开头文件；AAR 内 `AndroidManifest.xml` 不含 `<activity>` 声明；继续运行 `check_16k_alignment.py`。
- **`tools/android/test_package_aar.py`**：校验 `classes.jar` 包含全部 7 个核心类及字节码上限、拒绝 Java 12+ 字节码、校验双 Prefab 模块（`lunivect` 共享 `stl: "none"`、`lunivect_android_entry` 静态 `stl: "c++_static"` 与 `:lunivect` 导出依赖）、校验 `AndroidManifest.xml` 包名 `org.lunivect.sdk` 且无 `<activity>`、校验确定性输出与 16 KB 门禁。
- **`examples/android-aar-consumer/`**：重写为完整 `GameActivity` 消费工程：
  - 仅依赖本地 AAR 与 `androidx.appcompat:appcompat:1.6.1`、`androidx.core:core:1.9.0`、`androidx.annotation:annotation:1.3.0`（`android.useAndroidX=true`，`Theme.AppCompat.NoActionBar`，**不添加 `androidx.games:games-activity`**）；
  - `CMakeLists.txt` 仅通过 `find_package(lunivect REQUIRED CONFIG)` 链接 `lunivect::lunivect` 与 `lunivect::lunivect_android_entry`（启用 `LANGUAGES C CXX` / `LINKER_LANGUAGE CXX` 匹配 `c++_static` 依赖，并强制保留 `GameActivity_onCreate` 与 `Java_com_google_androidgamesdk_GameActivity_initializeNativeCode`）；
  - `consumer.c` 实现 `lnv_android_main`，打开 `LnvApp` 窗口（`LNV_GPU_BACKEND_AUTO`）、使用 `LnvRender2D` 绘制动画与触控指示、记录前后台切换与 `SURFACE_CREATED` / `SURFACE_DESTROYED` 并在 `LNV_EVENT_TERMINATING` 退出时清理 `r2d` / `app` / `ctx`。

## 2. 消费方接入说明

使用本 AAR 时**不要**同时添加 `androidx.games:games-activity` 依赖，否则会与 AAR `classes.jar` 内自带的锁定版 `GameActivity` / `GameTextInput*` 类冲突。仅需：
1. 开启 `android.useAndroidX=true` 与 `buildFeatures { prefab true }`，使用 AppCompat 主题（如 `Theme.AppCompat.NoActionBar`）；
2. 添加 `androidx.appcompat`、`androidx.core`、`androidx.annotation`；
3. CMake 中启用 `LANGUAGES C CXX`（纯 C 目标加 `LINKER_LANGUAGE CXX`），`find_package(lunivect REQUIRED CONFIG)` 后链接 `lunivect::lunivect`、`lunivect::lunivect_android_entry`、`android`、`log`、`m`，并加 `-Wl,-u,GameActivity_onCreate` 与 `-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode`。

## 3. 验证结果

- `python -m unittest discover -s tools/android -p "test_*.py" -v`：**21/21 通过**。
- `tools/docs/api_reference.py`、`tools/metagen/metagen.py`、`tools/checks/check_abi.py --check`：通过（`716` 基线函数、`1017` 基线常量、`249` experimental 类型）。
- Android NDK r30（API 26，`LNV_BUILD_SHARED=ON`，`-DLNV_WARNINGS_AS_ERRORS=ON`）：
  - `arm64-v8a` 与 `x86_64` 均构建通过；`llvm-nm -D --defined-only` 确认 `liblunivect.so` 零 C++ STL 动态导出且导出 `lnv_platform_android_entry_start`；`tests/shared/check_exports.cmake` 检查 `arm64` `liblunivect.so` 无多余导出（仅缺非 Android 的 D3D11/D3D12/Metal 接口）。
  - `llvm-nm -u` 确认 `liblnv_agdk.a` 依赖 `libc++`（`_ZNSt6__ndk1...`、`__cxa_throw` 等），故 `lunivect_android_entry` 标注 `stl: "c++_static"`。
- 离线 `javac -source 11 -target 11` 编译检查：`classes.jar` 共 18 个条目（25,495 字节），全部 `.class` 字节码 `major=55`（Java 11）。
- 确定性 AAR 打包与 16 KB 门禁：两次独立执行 `package_aar.py` 产出字节完全一致（53,799,972 字节，SHA-256 `3db676851cbaee653a9bcd4241a03ed2450b329553cfce06ef87fd4b4d8b5e4d`）；`check_16k_alignment.py --require-abi arm64-v8a --require-abi x86_64` 通过（4 个 ELF 镜像）。
- `examples/android-aar-consumer` 离线构建（Gradle 8.9 + AGP 8.2.1 + JBR 21，`--offline`，产物重定向至仓库外）：`BUILD SUCCESSFUL in 15s`（双 ABI 编译链接），`check_16k_alignment.py --require-abi arm64-v8a --require-abi x86_64` 通过（4 个 ELF 镜像）。
  - 踩坑记录：消费端初次仅声明 `LANGUAGES C` 导致 CMake 以 `clang` 链接而缺少 `libc++_static`；改为 `LANGUAGES C CXX` + `LINKER_LANGUAGE CXX` 后通过。
- 双 Android 真机验证（`MAIN+LAUNCHER` 冷启动、渲染心跳、触控、Home 退后台销毁 Surface 与回前台重建 Surface，测完均卸载并删除临时 APK）：
  - Android 13 平板（API 33，Adreno 650）：`TotalTime: 786 ms`，`backend=gles3`（命中 AUTO 回退），`2560x1600 scale=2.25`，`HEARTBEAT` 1→420 帧，`TOUCH down/up`，`SURFACE_DESTROYED` → `DID_ENTER_BACKGROUND` → `DID_ENTER_FOREGROUND` → `SURFACE_CREATED count=2`（同一 `LnvGpuDevice*` 保留），零错误。
  - Android 16 手机（API 36，Adreno 750）：`TotalTime: 352 ms`，`backend=vulkan`，`2274x1080 scale=2.62`，`HEARTBEAT` 1→600 帧，触控点击与滑动均收到 `TOUCH down/up`，`SURFACE_DESTROYED` → `DID_ENTER_BACKGROUND` → `DID_ENTER_FOREGROUND` → `SURFACE_CREATED count=2`（同一 `LnvGpuDevice*` 保留），零错误。
  - 备注：首轮手机端自动化脚本在 `input tap 300 400` 时未产生 `TOUCH` 事件，改为在确认窗口获得焦点后执行 `tap 800 500` 与 `swipe 400 400 900 500 200` 均成功触发 `TOUCH down/up`。
- 未测试项：尚未在 `x86_64` Android 模拟器运行；尚未接入 `ci.yml` 与 `check_release.py`。
- 附注（沿用原记录）：Part 5（AAudio）已在上述双真机完成 `lnv_audio_tests audio.` 32/32 通过验证。

## 4. 审查跟进（2026-12-21，`issuecomment-7904281459` 接口定案与小改）

- **回调表严格校验**：新增 `lnv_and_validate_agdk_ops_`（`src/platform/backend_android.c`），在 `lnv_platform_android_entry_start` 与 `lnv_platform_android_attach_activity_ex`（`ops != NULL` 时）校验 `ops->size >= sizeof(LnvAndroidAgdkOps)` 且 7 个必需回调均非 `NULL`，否则返回 `LNV_ERR_INVALID_ARGUMENT`（更大 `size` 按 v1 字段拷贝，兼容未来尾部追加）。移除原全局 `g_lnv_and_agdk_ops_buf_`，改由 `entry_start` 直接写入桥接结构并用线程局部覆盖状态支持 `attach_activity_ex`。
- **自定义入口支持（`LNV_ANDROID_DEFAULT_ENTRY=OFF`）**：
  - `include/lunivect/platform_android.h`：新增 `LNV_API LnvResult lnv_platform_android_attach_activity_ex(void *game_activity, const LnvAndroidAgdkOps *ops)` 与非 `LNV_API`（仅由静态库 `lunivect_android_entry` 提供、不在 `liblunivect.so` 中）的 `const LnvAndroidAgdkOps *lnv_android_entry_default_agdk_ops(void)`；`lnv_platform_android_attach_activity` 等价于 `ops == NULL`（无回调表时 `text_input` / `window_insets` 能力报告为 `false`，相关调用返回 `LNV_ERR_UNSUPPORTED`）。
  - `src/platform/CMakeLists.txt` & `src/platform/backend_android_entry.c`：Android 下始终构建 `lunivect_android_entry` 并提供 `lnv_android_entry_default_agdk_ops()`，`LNV_ANDROID_DEFAULT_ENTRY=OFF` 仅隐藏 `GameActivity_onCreate`。
  - `tests/platform/android_custom_entry_compile.c` & `tests/CMakeLists.txt`：新增 Android 编译链接用例 `lnv_android_custom_entry_compile`（以 `-DLNV_ANDROID_DEFAULT_ENTRY=0` 编译 `backend_android_entry.c`，自定义 `GameActivity_onCreate` 调用 `attach_activity_ex(activity, lnv_android_entry_default_agdk_ops())`）。
  - `tests/platform/test_platform_host.c`：扩充 `platform.host.android_stubs_and_backend`，覆盖 `NULL` `ops`、过小 `size`、全部 7 个必需回调为 `NULL`、以及更大 `size` 向前兼容路径（`mock_agdk_*` 置于 `#if !defined(__ANDROID__)` 内避免 Android 未使用函数警告）。
- **文档与生成物**：
  - `docs/rfc/0025-mobile-platform-gestures-and-a11y.md` §3.1.1 / §10.1 更新为“Claude 2026-12-21 确认”并补齐 `attach_activity_ex`、`lnv_android_entry_default_agdk_ops` 与 `ANDROID_STL=c++_static` 要求；
  - `DECISIONS.md` 登记 2026-12-21 定案记录；
  - `tools/metagen/skill_rules.md` 写明消费方必须使用 `ANDROID_STL=c++_static`（1.0 不支持 `c++_shared`），并重新生成 `SKILL.md`、`llms-full.txt`、`schemas/api.schema.json`、`docs/api/reference/`。
- **跟进验证结果**：
  - `check_abi.py --check` 通过（`716` 基线函数、`1017` 基线常量、`249` experimental 类型）；`check_repo.py` 除本机缺 DXC 1.9.2609 的 9 个着色器生成器外无报错。
  - `win-msvc-debug` 与 `win-clang-debug`：`lnv_platform_tests platform.host.` **31/31 通过**，`lnv_all_cpp_unity` 编译通过。
  - Android NDK r30（`arm64-v8a`、`x86_64`）：`lunivect`、`lunivect_android_entry`、`lnv_agdk`、`lnv_android_custom_entry_compile` 全部编译链接通过；`arm64/liblunivect.so` 零 C++ 导出，导出 `lnv_platform_android_entry_start` 与 `lnv_platform_android_attach_activity_ex`，**不含** `lnv_android_entry_default_agdk_ops`；`liblnv_android_custom_entry_compile.so` 导出 `GameActivity_onCreate` 并链接 `lnv_platform_android_attach_activity_ex`。
  - 独立 `-DLNV_ANDROID_DEFAULT_ENTRY=OFF` 构建（`arm64-v8a`）：`liblunivect_android_entry.a` 保留 `lnv_android_entry_default_agdk_ops` 且不含 `GameActivity_onCreate`。
  - 重新确定性打包 AAR 两次字节一致（`53,806,703` 字节，SHA-256 `25b831b20e770d22a8fb4424e5fb67be1d8c82381c42aa7745f0e4de9165a395`），AAR 与离线构建的消费端 APK（`BUILD SUCCESSFUL in 13s`）均通过 `check_16k_alignment.py`（4 个 ELF 镜像）。
