# PoC-7 结论报告：Android 窗口、GameActivity 与中文输入法验证（T2-AND-02）

> 日期：2026-12-05 · 执行：Neon（中文输入法真机操作：负责人） · 关联决策：[DECISIONS.md](../../../DECISIONS.md)（2026-12-05）
> PoC 工程与原始数据：`poc/7-android/`、`poc/7-android/data/`（实验代码，不得被 `src/` 引用或复制）
> 状态标注（AGENTS §6）：本报告全部实测在 **一台实体机（Xiaomi 23116PN5BC / Xiaomi 14 Pro，Android 16 / API 36，SM8650，Adreno 750，`arm64-v8a`）** 完成；其他 Android 版本（API 26–35）、其他厂商 GPU（Mali/PowerVR）、`armeabi-v7a`、分屏/多窗口与实体外接键盘均为 **未测试**。

---

## 1. 实验环境与构建配置

| 项 | 值 |
|---|---|
| 实体机 | Xiaomi 23116PN5BC（SM8650，`arm64-v8a`，非模拟器） |
| 系统版本 | Android 16（API 36） |
| GPU 与驱动 | `Adreno (TM) 750`，Vulkan 驱动版本 `0.762.36` |
| Android NDK | NDK r30（`30.0.16248370`，Clang 21.0.0） |
| Gradle / AGP / JDK | Gradle 8.9 / AGP 8.2.1 / JetBrains Runtime 21 / CMake 4.1.2 |
| GameActivity 制品 | `androidx.games:games-activity:4.4.2`（Google Maven，Apache-2.0，1 845 126 字节，Prefabs 静态库） |
| AAR SHA-256 锁定 | `16069bb61a34e9cc7a4f6b4cef0ddb9e2f3f61fe781b282787f574f8880ba38e`（锁定于 `poc/7-android/gradle/verification-metadata.xml`） |
| STL 配置 | `ANDROID_STL=c++_shared`（由 AAR 内 Prefab `abi.json` 强制要求） |
| 链接的 Lunivect 模块 | `Lunivect::Core` + `Lunivect::GPU`（Vulkan 后端，直接使用 `LNV_NATIVE_SURFACE_ANDROID`，无 PoC 私有 Vulkan 实现） |

### 依赖哈希校验负向测试

在 `poc/7-android/gradle/verification-metadata.xml` 中仅信任非 `androidx.games` 组（`<trust group="^(?!androidx\.games$).*" regex="true"/>`），对 `androidx.games:games-activity:4.4.2` 的 `games-activity-4.4.2.aar` 强制校验上述 SHA-256：
- 正常哈希：`:app:assembleDebug`、`:app:assembleRelease` 通过；
- 负向测试（篡改 SHA-256 末位后执行 `:app:checkDebugAarMetadata --rerun-tasks`）：Gradle 立即以退出码 1 失败并报告 `Dependency verification failed for configuration ':app:debugRuntimeClasspath': games-activity-4.4.2.aar`。

---

## 2. 核心问题一：NDK 23 预编译 `libgame-activity_static.a` 与 NDK r30 的兼容性

`games-activity-4.4.2.aar` 不含 C/C++ 源码，仅包含按 **NDK 23.1.7779620 + `c++_shared`** 预编译的 `libgame-activity_static.a`（`arm64-v8a` 体积 1 042 764 字节）、C/C++ 头文件与 `classes.jar`。实测结果分四项：

| 检查项 | 实测结果 | 详细说明 |
|---|---|---|
| **编译与链接** | **通过（0 报错、0 警告）** | `libgame-activity_static.a` 引用了旧版 libc++ 符号 `_ZNKSt6__ndk121__basic_string_commonILb1EE20__throw_length_errorEv` 与 `_ZNKSt6__ndk120__vector_base_commonILb1EE20__throw_length_errorEv`，NDK r30 的 `libc++_shared.so` 仍保留了这些兼容导出，LLD 链接干净通过。需显式加 `-Wl,-u,Java_com_google_androidgamesdk_GameActivity_initializeNativeCode` 防止静态库 JNI 入口被链接器 GC。另外 `gametextinput.h` 使用了 C++11 枚举底层类型语法（`enum GameTextInputSpanFlag : int32_t`），包含其头文件的桥接单元需以 C++ 编译。 |
| **常规运行与生命周期** | **通过** | 50 次退后台/恢复、4 次旋转、中文输入法与干净退出全程稳定，无 ABI 错乱、异常或崩溃。 |
| **ART CheckJNI** | **通过（0 警告、0 错误）** | Debug APK（`debuggable=true`）运行时 ART 自动启用 `Late-enabling -Xcheck:jni`；全量压测与 IME 会话期间 logcat 中 CheckJNI 报错数为 0。 |
| **ASan（`-fsanitize=address`）** | **受限 / 在 Android 16 实机上无法通过 `wrap.sh` 运行** | 详见下文实测拆解。 |

### ASan 实测拆解（Android 16 / API 36，`arm64-v8a` 原厂 ROM）

1. **构建与覆盖局限**：开启 `-Ppoc7Asan=true`（对 `poc7_android` 与 Lunivect 目标启用 `-fsanitize=address -fno-omit-frame-pointer`）可零报错编译并链接 `libclang_rt.asan-aarch64-android.so`；但因 `libgame-activity_static.a` 是预编译二进制，ASan **无法对 GameActivity / GameTextInput 内部代码插桩**。
2. **官方 `wrap.sh/asan.sh` 在 Android 16 实机上触发 `SIGILL`（signal 4）**：
   - 经 `adb shell` 最小复现实验隔离验证（不涉及任何 Lunivect 或 GameActivity 代码）：
     - `LD_PRELOAD="libclang_rt.asan-aarch64-android.so" /system/bin/true` → `RC=0`（ASan 初始化成功）；
     - `LD_PRELOAD="libc++_shared.so" /system/bin/true` → `RC=0`；
     - `LD_PRELOAD="libclang_rt.asan-aarch64-android.so libc++_shared.so" /system/bin/true`（即 NDK r30 自带 `wrap.sh/asan.sh` 为绕过 NDK #988 写的预加载组合）→ 立刻 **`Illegal instruction`（`SIGILL`，退出码 132）**；
     - 仅预加载 `libclang_rt.asan-aarch64-android.so` 启动 `/system/bin/app_process64 ... RuntimeInit` → 打印 `AddressSanitizer Init done` 后立刻 **`Illegal instruction`**（`wrap.sh terminated by signal 4`），尚未进入任何应用代码。
3. **不打包 `wrap.sh` 时的对照观察**：
   - 默认 `allowNativeHeapPointerTagging=true`：进入 `initializeNativeCode_native`（`GameActivity.cpp:507`，NDK 23 `std::string::operator=` → NDK r30 `libc++_shared.so` `__assign_external` → ASan `___interceptor_strlen`）时在带 Scudo TBI 标记的堆指针上立即触发 `SEGV`。
   - 设 `allowNativeHeapPointerTagging=false`：顺利进入 `android_main`，初始化 Vulkan（`Adreno 750`）并成功渲染首帧（`FRAME_OK total=1`，`1080×2400`），约 0.6 s 后因无 `wrap.sh` 设置 `allow_user_segv_handler=1`，ART JIT 在 `java.lang.ref.Reference.refersTo` 触发隐式空指针检查 SIGSEGV 时被 ASan 抢先截获中止。

**小结**：NDK 23 预编译静态库当前可与 NDK r30 在 `c++_shared` 下正常链接运行并通过 CheckJNI，但它绑定了 NDK 23 的旧 libc++ 兼容符号（未来 NDK 大版本若移除兼容导出即断裂）、无法被 Sanitizer/LTO 覆盖，且强迫整包走 `c++_shared` 并放大了 Android 16 上与 `wrap.sh` 的兼容性摩擦。

---

## 3. 核心问题二：`libc++_shared.so` 体积开销实测

原始测量数据见 [poc/7-android/data/apk_sizes.json](../../../poc/7-android/data/apk_sizes.json)（`arm64-v8a` 单 ABI，未开启 R8/ProGuard 代码压缩）：

| 制品 / 条目 | Debug APK（原始 / 压缩） | Release APK（原始 / 压缩） | 占比（Release 原生库） |
|---|---:|---:|---:|
| 整个 APK | 3 756 598 B（3.58 MiB） | 2 913 934 B（2.78 MiB） | — |
| `lib/arm64-v8a/libpoc7_android.so`（Lunivect Core + GPU Vulkan + VMA + Volk + GameActivity 静态库 + PoC 胶水） | 669 384 B / 277 046 B | **295 432 B / 129 098 B** | 17.2% 原始 / 21.7% 压缩 |
| **`lib/arm64-v8a/libc++_shared.so`** | 1 423 696 B / 515 939 B | **1 423 696 B / 466 338 B** | **82.8% 原始 / 78.3% 压缩** |
| 全部 `.dex`（含 `appcompat:1.6.1` + `games-activity:4.4.2`，未开 R8） | 6 417 372 B / 2 518 092 B | 5 396 516 B / 1 913 451 B | — |

关键结论：
- 仅 `libc++_shared.so` 一项就带来 **1.36 MiB 未压缩 / 455.4 KiB 压缩** 的固定开销，是整个原生业务动态库 `libpoc7_android.so`（288.5 KiB 原始 / 126.1 KiB 压缩）的 **4.82 倍原始体积 / 3.61 倍压缩体积**。
- 此外，`GameActivity` 继承自 `androidx.appcompat.app.AppCompatActivity`，在未开 R8 压缩时连带拉入约 5.15 MiB 原始 DEX（压缩后约 1.82 MiB）；正式应用集成文档需提示开启 R8 以裁剪未用 AppCompat 类，或在未来评估纯 `Activity` 壳方案。

---

## 4. Vulkan 交换链生命周期与稳定性压测

PoC-7 直接链接 `Lunivect::GPU` 的 Vulkan 后端（`LNV_NATIVE_SURFACE_ANDROID`、`LNV_GPU_FORMAT_RGBA8_UNORM`、`LNV_GPU_PRESENT_FIFO`），严格在 `APP_CMD_INIT_WINDOW` 创建交换链、`APP_CMD_TERM_WINDOW` 销毁交换链，并在 `APP_CMD_WINDOW_RESIZED` / `APP_CMD_CONFIG_CHANGED` / `APP_CMD_CONTENT_RECT_CHANGED` 及窗口尺寸变化时调用 `lnv_gpu_swapchain_resize`。

在 Xiaomi 14 Pro 上使用 `poc/7-android/scripts/run_stress.py --cycles 50` 实测（原始数据见 [poc/7-android/data/stress_report.json](../../../poc/7-android/data/stress_report.json)）：

| 测试项目 | 结果 | 实测指标 |
|---|---|---|
| 冷启动与首帧 | **通过** | `Adreno (TM) 750`（driver `0.762.36`），`1080×2400`，冷启动约 `285–320 ms`，稳态 120 FPS |
| **50 次退后台 / 恢复压测** | **50/50 通过** | 全程同进程（`pid=11681`），`sc_creates=51`、`sc_destroys=50`，单次切换平均 `1.83 s`（最小 `1.531 s`、最大 `2.422 s`），`render_err=0`、`lnv_warn=0`、`lnv_err=0` |
| **50 次切换前后堆内存对比** | **0 字节增长** | 第 1 次切换前 `live_bytes=135,552`；第 50 次恢复后 `live_bytes=135,552`（由 `LnvTrackingAllocator` 实测） |
| **4 方向屏幕旋转** | **4/4 通过** | `landscape (2274×1080, sc_resizes=1)` → `rev_portrait (1080×2400, sc_resizes=2)` → `rev_landscape (2274×1080, sc_resizes=3)` → `portrait (1080×2400, sc_resizes=4)`；累计渲染 3 898+ 帧，`render_err=0`，`live_bytes=135,552` |
| **干净退出与泄漏检查** | **通过** | 触发 `Activity.finish()` → `APP_CMD_DESTROY`，退出时 `LnvTrackingAllocator` 报告 `live_bytes=0`，`lnv_warn=0`、`lnv_err=0`、`render_err=0` |
| **Logcat 异常检查** | **0 条** | 0 条 CheckJNI / AndroidRuntime / Vulkan / 致命错误 |

**工程备注（给正式的 Android 平台后端任务（Phase 3 任务书编号））**：
- `AndroidManifest.xml` 中需配置 `android:configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboardHidden|keyboard|navigation|uiMode|density"`，避免旋转时重建 Activity 导致原生线程和 GPU 设备重启；
- 当 `APP_CMD_TERM_WINDOW` 到达时必须立刻停止出帧并销毁 `LnvGpuSwapchain`，保留 `LnvGpuDevice` 及其资源，待下次 `APP_CMD_INIT_WINDOW` 重建交换链——该路径在本 PoC 经 50 轮验证完全稳定。

---

## 5. GameTextInput 中文输入法真机实测

在 Xiaomi 14 Pro 上由负责人手动操作完成中文输入法全流程测试（唤起键盘 → 拼音选词上屏 → 连续多词输入 → 退格逐字删除 → 中英数字标点混输 → 收起键盘），原生层记录全部 43 条 `TEXT_INPUT` 事件的完整 UTF-8 字节与十六进制转储（原始数据见 [poc/7-android/data/ime_events.json](../../../poc/7-android/data/ime_events.json)），全程 0 条 JNI/ART/Vulkan 错误或警告。

### 关键实测样本（摘自 `ime_events.json` 与 logcat）

| 序号 / 事件 | `byte_len` | `selection` | `composing` | UTF-8 文本 | 观察 |
|---|---:|---|---|---|---|
| 唤起键盘（点击上半屏） | — | — | — | — | `APP_CMD_SOFTWARE_KB_VIS_CHANGED visible=1`，`ime_insets=[0,0,0,828]`，Vulkan 持续 120 FPS |
| `TEXT_INPUT #1` | 6 | `[2,2)` | `[-1,-1)` | `"于都"` | 2 汉字 = 6 UTF-8 字节（`e4ba8ee983bd`），`sel` 为 2（**UTF-16 码元**） |
| `TEXT_INPUT #6..#10` | 12 → 36 | `[4,4)` → `[12,12)` | `[-1,-1)` | `"于都你好"` → `"于都你好你好你好你好你好"` | 连续多词中文上屏无乱码、无截断 |
| `TEXT_INPUT #11..#18` | 33 → 12 | `[11,11)` → `[4,4)` | `[-1,-1)` | 逐字删回 `"于都你好"` | 每次退格精准减 3 字节（不破坏 UTF-8 多字节边界）；同时伴随 `KEY_EVENT action=1 keyCode=67` |
| `TEXT_INPUT #20..#41` | 13 → 32 | `[5,5)` → `[24,24)` | `[-1,-1)` | `"于都你好Lavvxvdjjbxhxh81634."` | 中英数字标点混输正常（4×3 + 20 = 32 字节；4 + 20 = 24 UTF-16 码元） |
| 收起键盘（点击下半屏） | 32 | `[24,24)` | `[-1,-1)` | 同上 | `APP_CMD_SOFTWARE_KB_VIS_CHANGED visible=0`，`ime_insets=[0,0,0,0]` |

### 给正式的 Android 平台后端任务（Phase 3 任务书编号）的 4 条必避陷阱

1. **`selection` 与 `composingRegion` 的索引单位是 Java UTF-16 码元（`jchar`），不是 `text_UTF8` 的 UTF-8 字节偏移**：
   - 如上表实证：`"于都"` 的 `len=6` 而 `sel=[2,2)`；`"于都你好Lavvxvdjjbxhxh81634."` 的 `len=32` 而 `sel=[24,24)`。
   - **要求**：Android 后端在把 `GameTextInputState` 转给 Lunivect Text/UI（统一使用 UTF-8 字节偏移）之前，必须做 **UTF-16 码元索引 ↔ UTF-8 字节偏移** 双向换算，并正确处理代理对（Emoji / U+10000 以上字符）。
2. **`GameTextInputState` 是全量幂等快照，而非增量事件**：
   - 唤起/收起键盘或重同步时会重复推送完整文本（如 `#2..#5`、`#29..#30`）。后端必须将其视为完整缓冲替换同步，不得按增量追加。
3. **退格键双路径派发去重**：
   - 退格时系统既会更新 `GameTextInputState`（文本缩短），又会派发 `KEY_EVENT action=1 keyCode=67`（`KEYCODE_DEL`）。当 IME 激活并由 `GameTextInput` 接管文本编辑时，平台后端不能把 `KEYCODE_DEL` 再次路由成一次额外删除。
4. **预编辑组合区（`composingRegion`）与界面避让**：
   - 本次使用默认 `EditorInfo` 时，系统中文拼音输入法将候选词留在输入法自带候选栏中，点选后以 `commitText` 整词上屏（`comp=[-1,-1)`），因此界面上输入流程顺畅、但不同输入法或不同 `EditorInfo.inputType`（显式设 `TYPE_CLASS_TEXT`）会使用 `setComposingText` 推送非空 `comp=[start,end)`。正式后端需同时支持 `composingRegion` 下划线态与无组合区直接上屏态，并消费 `ime_insets`（本机实测底栏 `828 px`）将输入框避让到软键盘上方。
   - 负责人体验反馈「输入正常只是没显示文字」：PoC-7 仅用清屏色反馈状态、未做字形渲染，正式版需通过 `T2-TEXT-01` + `T2-R2D-03` 渲染文本、光标与组合区下划线。

---

## 6. 正式的 Android 平台后端任务（Phase 3 任务书编号）建议：预编译 AAR vs 从 AGDK 源码编译

基于以上实测数据，**建议正式的 Android 平台后端任务（Phase 3 任务书编号）采用「从 AGDK Apache-2.0 源码以 NDK r30 编译 GameActivity + GameTextInput」方案**，而非继续链接 Google Maven 预编译 AAR。

### 方案对比

| 维度 | 方案 A：从 AGDK 源码编译（**推荐**） | 方案 B：继续用预编译 AAR（`games-activity:4.4.2`） |
|---|---|---|
| **STL 与 APK 体积** | 可与 Lunivect Android 预设一致使用 `c++_static`，**直接省去 1.36 MiB 原始 / 455 KiB 压缩的 `libc++_shared.so`** | 被 Prefab `abi.json` 强制绑定 `c++_shared`，固定增加 1.36 MiB 原始体积（约为原生库本身的 4.8 倍） |
| **NDK 工具链与 ABI 一致性** | 统一使用 NDK r30（Clang 21）与统一编译选项 / LTO，无跨 NDK 23→30 的旧 libc++ 符号兼容隐患 | 依赖 NDK 23 预编译静态库与 NDK r30 `libc++_shared.so` 的向后兼容符号，后续升级 NDK 存在断裂风险 |
| **Sanitizer 与调试** | GameActivity / GameTextInput 可与 Lunivect 一起接受 ASan/HWASan/UBSan 插桩与源码级调试 | 静态库为黑盒预编译产物，无法插桩；且强制 `libc++_shared.so` 在 Android 16 上与官方 ASan `wrap.sh` 冲突（`SIGILL`） |
| **依赖审计与供应链** | 符合 ADR-0009 / `third_party/MANIFEST.json` 源码入库规范，锁定 AGDK commit + Apache-2.0 许可，零第三方预编译二进制 | 依赖外部预编译 `.a` 与 `.jar`，需额外维护 Gradle `verification-metadata.xml` |
| **维护成本** | 需将 AGDK 对应 tag 的 Java 类（`GameActivity.java`、`InputEnabledSurfaceView.java`、`gametextinput` Java 侧）随 Android Gradle 模板打包，升级时手动同步 tag（GameActivity 源码规模小，约 10 余个文件，可控） | Gradle 一行依赖即可升级 |

### 落地建议

1. **默认路线（推荐写入正式的 Android 平台后端任务（Phase 3 任务书编号）ADR）**：在 `third_party/`（登记进 `third_party/MANIFEST.json`，Apache-2.0）引入 AGDK 锁定 tag 的 `game-activity` + `game-text-input` C/C++ 与最小 Java 源码，用 NDK r30 + `c++_static` 编译（与 `CMakePresets.json` 的 `android-arm64-*` 预设完全统一）。
2. **宿主嵌入例外**：若下游应用已自带 `androidx.games:games-activity` 且项目本身使用 `c++_shared`，Lunivect 的 Android 平台适配层只依赖标准 `GameActivity` C 接口，仍可兼容以 `c++_shared` 链接宿主提供的 GameActivity（本 PoC 已验证该路径可行）。
