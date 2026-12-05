# PoC-7: Android Window + GameActivity 4.4.2 + Vulkan Swapchain + Chinese IME

对应任务：`T2-AND-02`（见 `TASKS.md` 与 `docs/poc/results/poc-7.md`）。

本目录是一次性工程验证，**禁止将本目录代码复制到 `src/`**（`AGENTS.md` §2.8）。

## 1. 验证目标

1. 通过 Gradle + Prefab 引入 `androidx.games:games-activity:4.4.2`（`game-activity::game-activity_static`），并在 `gradle/verification-metadata.xml` 中锁定其 AAR SHA-256（`16069bb61a34e9cc7a4f6b4cef0ddb9e2f3f61fe781b282787f574f8880ba38e`）。
2. 使用 NDK r30（`30.0.16248370`）+ `ANDROID_STL=c++_shared` 链接 `Lunivect::Core`、`Lunivect::GPU`（Vulkan）与预编译 `libgame-activity_static.a`（NDK 23），实测链接、CheckJNI、ASan 与 `libc++_shared.so` 体积开销。
3. 验证 Lunivect Android Vulkan 交换链（`LNV_NATIVE_SURFACE_ANDROID`）随 `APP_CMD_INIT_WINDOW` / `APP_CMD_TERM_WINDOW` 创建/销毁，在实体机上执行 50 次退后台/恢复与 4 方向屏幕旋转压测，并验证干净退出时 `LnvTrackingAllocator` 零泄漏（`live_bytes=0`）。
4. 在实体机上通过 `GameTextInput` 实测中文输入法（拼音组合、候选词上屏、退格、光标选区、中英标点混输、收起键盘）。

## 2. 构建前提与命令

1. 准备 `poc/7-android/local.properties`（不提交进仓库，Windows 路径用正斜杠）：

```properties
sdk.dir=<Android SDK 路径>
cmake.dir=<CMake >= 3.25 路径>
```

2. 使用 Gradle 8.9 + JDK 17/21（JBR 21）+ Android NDK `30.0.16248370` 构建：

```powershell
# Debug APK（含 CheckJNI）
gradle -p poc/7-android --console=plain :app:assembleDebug

# Release APK（用于体积测量）
gradle -p poc/7-android --console=plain :app:assembleRelease

# 可选：ASan Debug APK（仅用于兼容/运行时验证）
gradle -p poc/7-android --console=plain -Ppoc7Asan=true :app:assembleDebug
```

> 产物 `app/build/outputs/apk/...`、`app/.cxx/`、`local.properties` 与 `.aar` 均在 `.gitignore` 中，禁止提交进仓库。

## 3. 自动化压测（50 次退后台/恢复 + 4 次屏幕旋转 + 干净退出）

```powershell
python poc/7-android/scripts/run_stress.py `
  --apk poc/7-android/app/build/outputs/apk/debug/app-debug.apk `
  --cycles 50 `
  --out-dir out/neon/poc7-stress
```

## 4. 中文输入法（GameTextInput）手动测试步骤

1. 在电脑端启动捕获脚本（会重启应用并实时打印所有 `TEXT_INPUT` / `IME` / `INSETS` 事件）：

```powershell
python poc/7-android/scripts/capture_ime.py --out-dir out/neon/poc7-ime
```

2. 在已连接的 Android 实体机上按以下清单操作：
   - **步骤 A（唤起键盘）**：点击屏幕上半部分，确认系统中文输入法弹出、屏幕背景色调变化、终端打印 `APP_CMD_SOFTWARE_KB_VIS_CHANGED visible=1` 与非零 `ime_insets`。
   - **步骤 B（拼音组合与上屏）**：依次输入拼音 `nihao`（观察组合区 `comp=[start,end)` 是否实时上报），再点击候选词「你好」上屏（观察 `comp` 归 `[-1,-1)`、`text` 与 UTF-8 hex 字节）。
   - **步骤 C（词句输入与退格）**：输入中文词句（例如「图形渲染测试」），按退格键删除最后 2 个汉字，观察 `sel` 与 `text` 变化。
   - **步骤 D（中英混输与标点）**：输入中英混合 + 中文标点（例如 `Lunivect，测试123！`），确认无乱码或截断。
   - **步骤 E（收起键盘）**：点击屏幕下半部分（或输入法自带收起键），确认键盘收起且 `APP_CMD_SOFTWARE_KB_VIS_CHANGED visible=0` / `ime_insets=[0,0,0,0]`。
3. 完成后在终端按 `Ctrl+C` 停止采集；结果会保存到 `out/neon/poc7-ime/ime_events.json` 与 `out/neon/poc7-ime/ime_logcat.txt`。
