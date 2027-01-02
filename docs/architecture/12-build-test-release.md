# 12 · 构建、测试与发布方案

> 状态：Phase 0 草案 · 2026-12-01

## 1. 构建系统

- **CMake ≥ 3.25**（使用 `CMakePresets.json` 管理配置）。本机已装 CMake 4.1.2。
- 编译器基线（PoC-1 中验证并锁定最低版本）：MSVC 2022（v143）、clang ≥ 17、gcc ≥ 12、Apple clang（Xcode 当前版本 − 1）。
- 语言：自有代码 `C17`（`/std:c17`、`-std=c17`），同时保证可作为 `C++17` 编译（合并发行版要求）；后端可用 C++17 / Objective-C。
- 警告：`/W4`、`-Wall -Wextra -Wpedantic -Wconversion -Wshadow`；CI 中 `-Werror`/`/WX`。
- 不使用编译器扩展作为必要条件（`__attribute__` 等通过宏包装并提供回退）。

### 1.1 CMake 目标与选项

```cmake
find_package(Lunivect 0.1 REQUIRED COMPONENTS Core GPU Render2D Text UI Layout App)
target_link_libraries(MyApp PRIVATE Lunivect::App Lunivect::Layout)  # 传递依赖自动带入
```

任务书 §23 示例中的 `Lunivect::Graphics2D` 对应本设计的 `Lunivect::Render2D`（"Graphics" 已拆分为 `GPU` / `Render2D` / `Render3D`，见模块文档）。

| 选项 | 默认 | 说明 |
|---|---|---|
| `LNV_ENABLE_<MODULE>` | 视平台 | 模块开关（见模块文档 §5），依赖校验在配置阶段完成 |
| `LNV_GPU_D3D11/VULKAN/METAL/D3D12` | 平台默认 | 图形后端 |
| `LNV_PLATFORM_SDL3/WIN32/ANDROID` | 平台默认 | 平台后端。`LNV_PLATFORM_SDL3`：Windows、macOS、Linux 默认 ON，Android/iOS 不可用；从 `third_party/SDL3` 构建静态的 `SDL3::SDL3-static`，只开视频与对话框子系统（`third_party/CMakeLists.txt`）。Linux 构建需要 X11、Wayland、xkbcommon、libdecor、D-Bus/IBus 的开发包（CI 的 apt 列表），SDL 在运行时动态加载它们 |
| `CMAKE_OSX_DEPLOYMENT_TARGET` | macOS 上 12.0 | CMake 自己的变量。没有写时由顶层 `CMakeLists.txt` 给（作为子目录加进别的工程时也给，只管 Lunivect 自己的目标）；见 [11](11-cross-platform.md) §1 |
| `LNV_BUILD_SHARED` | OFF；`win-msvc-release`、`linux-gcc-release`、`android-arm64-release` 预设为 ON | 模块库（`Lunivect::Core`、`Lunivect::GPU`）始终是静态库；该选项另外构建一个包含所有已启用模块的动态库 `Lunivect::Lunivect`（`liblunivect.so` / `lunivect.dll`）。它只导出 `LNV_API` 声明的函数，静态链接进来的 volk、VMA 和 C++ 运行时符号都隐藏（`shared.exports` 测试核对，TD-006）。消费者链接它时会得到 `LNV_SHARED` 定义 |
| `LNV_BUILD_TOOLS/TESTS/EXAMPLES/BENCHMARKS/STUDIO` | 开发者 ON | — |
| `LNV_SANITIZE` | 空 | `address;undefined` / `thread` |
| `LNV_FUZZ` | OFF | 构建 libFuzzer 目标（clang） |
| `LNV_LTO` | Release ON | IPO/LTO |
| `LNV_DEAD_STRIP` | ON | 非 Debug 构建启用按节裁剪（`T5-PERF-06`）：Linux（GNU ld/lld）对 `src/**` 与全部 `third_party/**` 加 `-ffunction-sections -fdata-sections` 并链接 `-Wl,--gc-sections`；macOS/iOS 链接 `-Wl,-dead_strip`；Android NDK r30 在非 Debug 构建默认已开启（`flags.cmake:29-30,88-89`、`android-legacy.toolchain.cmake:463-464,518-520`）；MSVC 与 clang-cl 的 Release 默认 `/Gy` + `/OPT:REF,ICF`，只作用于函数，因此对 `src/**` 再加 `/Gw`，没用到的常量数据（主要是着色器）也能去掉。`/Gw` 会让内容相同的只读常量合并成同一个地址，所以 `src/**` 不得靠比较两个常量对象的地址来区分它们；第三方代码不加（实测只再省约 30 KB，却要逐个核对这一点）。核对结论：`src/**` 无构造函数/析构函数或自定义段，`third_party/**` 仅 SDL3 含标记 `used` 的 `.note.dlopen`（且当前 `SDL_DLOPEN_NOTES=OFF`） |
| `LNV_DEPS_PROVIDER` | `vendored` | `vendored`（third_party 源码）/ `system` / `vcpkg` |

#### 静态库消费者如何获得裁剪收益（`T5-PERF-06`）

`Lunivect::*` 及其静态第三方依赖（`SDL3`、`HarfBuzz`、`FreeType`、`dav1d` 等）在非 Debug 下已按独立节/原子编译，但**最终裁剪发生在链接最终可执行文件或共享库时**。消费者使用静态库时，需在**自己的最终链接目标**打开对应链接选项（若链接的是 `LNV_BUILD_SHARED=ON` 的 `liblunivect.so`，导出符号均为 GC 根，裁剪收益已内置在共享库内）：

- **Linux（GNU ld / lld）**：`target_link_options(MyApp PRIVATE -Wl,--gc-sections)`（同时建议给应用自身源文件加 `-ffunction-sections -fdata-sections`）；
- **macOS / iOS（ld64 / ld-prime）**：`target_link_options(MyApp PRIVATE -Wl,-dead_strip)`（Mach-O 原生支持 subsections-via-symbols）；
- **Android（NDK r30）**：Release / RelWithDebInfo / MinSizeRel 默认已启用；
- **Windows（MSVC、clang-cl）**：Release 默认启用 `/OPT:REF,ICF`；自己编译 Lunivect 源码（例如单文件合并版）时给它加 `/Gy /Gw`，否则没用到的着色器数据会留在程序里。

### 1.2 第三方依赖管理

- `third_party/<name>/` 存放**未修改**的上游源码（必要补丁放 `third_party/patches/`，逐个说明理由）。
- `third_party/MANIFEST.json`：名称、版本、上游 URL、提交哈希/压缩包 SHA-256、SPDX 许可证标识、许可证文件路径、使用模块。CI 校验源码哈希与清单一致。
- **实现（T1-DEP-01，2026-12-03）**：`tools/deps/deps.py`。
  - 清单另有 `tag`、`files`（取哪些上游文件）、`tree_sha256`（目录内容哈希，定义与复现命令见脚本说明）、`own_files`（`third_party/` 顶层我们自己的文件）。
  - `deps.py verify`：Linux 仓库检查和 Windows 各跑一次。依赖文件被修改、增删，或目录里出现未登记的内容，都会失败。
  - `deps.py import <name>`：克隆锁定的标签并核对提交号，按 git 里存的原始字节复制文件，不受本机行尾设置影响。
  - `deps.py notices`：生成根目录的 `THIRD_PARTY_NOTICES.txt`，登记在 `generated.json` 中由 CI 比对。
  - `.gitattributes` 对 `third_party/*/**` 关闭行尾转换。第三方代码用 `lnv_apply_third_party_defaults` 编译：语言标准和 sanitizer 与项目一致，但不开警告。
- 构建**不联网**。更新依赖走单独 PR，附上游变更摘要与安全公告检查。

### 1.3 着色器构建

- 内置着色器源码为 HLSL（或 Slang，PoC-2 决定），构建时由 `tools/shaderc` 编译为 DXBC（D3D11）、SPIR-V（Vulkan）、MSL/metallib（Metal），生成 C 头文件（字节数组）嵌入库中。
- 生成物同时**提交到仓库**（`src/<module>/shaders/generated/`），原因：合并发行版与源码集成用户不应被迫安装着色器编译器；D3D11 的 DXBC 只能由 Windows 上的 FXC 生成。CI 重新生成并比较，生成物与源码不一致即失败。
- 重新生成需要三个编译器：
  - FXC（Windows SDK）；
  - DXC 与 SPIRV-Cross：版本锁定在 `tools/shaderc/toolchain.json`。用 `python tools/shaderc/fetch_toolchain.py --dest <目录>` 安装，再设置它打印的 `LNV_DXC`、`LNV_SPIRV_CROSS`。
- CI 中：
  - Windows（msvc-debug）安装并缓存这套工具，重新生成后比对；
  - Linux 的仓库检查用 `spirv-val` 校验入库的 SPIR-V（`tools/shaderc/validate.py`）；
  - macOS 工作流 `macos.yml` 用 `xcrun metal` 编译入库的 MSL（不在 PR 上运行，见 §4）。

### 1.4 Vulkan 测试环境（T1-GPU-03）

- 编译不需要 Vulkan SDK：头文件、volk、VMA 都已入库。
- 运行 Vulkan 测试需要 Vulkan 加载器和一个设备，默认用 lavapipe（`SOFTWARE`）：
  - Linux：`libvulkan1`、`mesa-vulkan-drivers`、`vulkan-validationlayers`；
  - Windows：mesa-dist-win 的 lavapipe，用 `VK_ADD_DRIVER_FILES=<目录>\x64\lvp_icd.x86_64.json` 加入，与 GPU 驱动并存。提权（管理员）进程里加载器会忽略这类变量，需要把该文件注册到 `HKLM\SOFTWARE\Khronos\Vulkan\Drivers`（CI 就是这样做的）。
- 测试开关（`tests/gpu/render_fx.h`）：
  - `LNV_TEST_VK_VALIDATION=1`：打开验证层（含同步验证）；层不在 Vulkan 的默认搜索路径时，用 `VK_ADD_LAYER_PATH` 指定；
  - `LNV_TEST_VK_HARDWARE=1`：改用硬件设备；
  - `LNV_TEST_VK_OPTIONAL=1`：没有任何 Vulkan 设备时打印 SKIP，只用于连加载器都没有的机器。
  - `LNV_TEST_VK_PRESENT_OPTIONAL=1`：Windows 上进程运行在不显示的桌面时（KI-035，某些沙箱化的命令执行环境），`gpu.vulkan.swapchain` 打印 SKIP；在 `Default` 桌面上照常运行。
  - `LNV_TEST_TIMESTAMPS_OPTIONAL=1`：设备不支持 GPU 时间戳查询（`caps.timestamp_queries == false`）时，在校验 `LNV_ERR_UNSUPPORTED` 后打印 SKIP；未设时记为失败。
  - 约定：能力缺失时默认算失败，只有设了对应的 `*_OPTIONAL` 才打印 SKIP。CI 不设这些变量（没有 Vulkan 加载器的 runner 上的 `LNV_TEST_VK_OPTIONAL`，以及 macOS 上因 KI-038 设置的 `LNV_TEST_TIMESTAMPS_OPTIONAL` 除外），所以 CI 该覆盖的能力不会变成悄悄跳过。CI 不显示通过的测试的输出，只靠 SKIP 行无法从日志里确认。
- CI：
  - Linux 四个任务都运行 Vulkan 测试，其中两个普通构建开验证层；
  - sanitizer 任务对 lavapipe、LLVM、加载器和验证层使用 `tests/sanitizers/` 下的抑制文件，并预加载 lavapipe，否则它在销毁实例时被卸载，抑制规则就匹配不上。Lunivect 自己的问题照常报告；
  - Windows 四个任务把 lavapipe 注册进注册表后运行 Vulkan 测试，不开验证层（KI-022）。

### 1.5 Android 设备上的测试（T1-AND-01）

- **NDK**：
  - 锁定 r30（`30.0.16248370`）。配置时 `cmake/LunivectAndroid.cmake` 读取 NDK 的 `source.properties`，版本不对就报错；
  - 有意试别的 NDK 时，加 `-DLNV_ANDROID_NDK_CHECK=OFF`，此时只给警告。
- **做给应用用的 AAR**：预设 `android-package-arm64`、`android-package-x86_64` 各编一份共享库，`tools/android/package_aar.py` 合成一个包；三条命令和用法在 `docs/guides/10-android-app.md`。`tools/android/test_package_aar.py` 查包里的类、R8 的规则和指南里的代码。
- **运行**：`ctest --preset android-arm64-debug`（或 `-release`）在连着的设备上运行全部测试。
  - CTest 通过 `CMAKE_CROSSCOMPILING_EMULATOR` 调用 `tools/android/adb_run.py`。脚本把每个测试程序推到 `/data/local/tmp/lunivect`，在那里运行，并返回程序的退出码。
  - 参数里的主机文件（fuzz 语料）也会推过去。
  - Golden 测试：参考图推到设备上，渲染输出拉回 `<build>/golden-out/`。
  - `shared.golden.*` 要用的 `liblunivect.so` 会和测试程序一起推送，并通过 `LD_LIBRARY_PATH` 找到。
- **设备选择**：
  - 连着多台设备时，用 `ANDROID_SERIAL` 指定；
  - adb 不在 PATH 上时，用 `ADB` 指定可执行文件；
  - `python tools/android/adb_run.py --info` 打印型号、Android 版本、ABI、SoC、驱动，以及是否是模拟器。测试记录要附上这些信息。
- **设备上的 GPU**：Android 没有软件光栅化器，所以 Android 构建的测试都带 `LNV_TEST_VK_HARDWARE=1` 和 `LNV_GOLDEN_HARDWARE=1`。Golden 场景在设备的 GPU 上渲染，再与 lavapipe 参考图（`tests/golden/ref/vulkan/`）按同一规则比较。
  - `LNV_GOLDEN_KEEP=1` 让每个场景都写出渲染结果，便于查看；
  - `ctest -V` 会打出每个场景的差异统计。
- **设备上的打字**：`python tools/android/ime_probe.py`（先 `gradle -p examples/android-hello assembleDebug`）。
  - 例子程序通过系统交给输入法的同一个 `InputConnection` 打字：组合、上屏、改词、表情、删除键、密码、长度上限、应用中途改写、打字时换文本框、长文字、随机编辑，每一步都比对控件和输入法手里的文字和选区。大约两分钟。
  - 改了 `backend_android.c`、`mobile_text.c` 或文本控件里和软键盘有关的部分，就要跑一次。CI 没有设备，跑不了；屏幕要亮着、没有锁。
- **设备上量帧时间**：
  - 画到纹理：`python tools/android/adb_run.py <构建目录>/benchmarks/bench-frame-parts --scene all --seconds 8 --hz 120`，屏幕锁着也能跑；
  - 真窗口：`benchmarks/android`（先 `gradle -p benchmarks/android assembleRelease`，包名 `org.lunivect.framebench`），用法写在 `BenchActivity.java` 开头，结果在日志的 `LunivectBench` 里。屏幕要亮着、没有锁；有的系统装的时候要在屏幕上点同意。用完 `adb uninstall org.lunivect.framebench`。
- **限制**：
  - 设备上不开验证层（Android 版验证层没有推到设备上）；
  - 只有 arm64-v8a 一种构建。x86_64 模拟器（如 MuMu）要通过 arm64 转译运行：转译后互斥锁不互斥，也没有 Vulkan 设备，结果只作参考（KI-023），验收以真机为准。
  - CI 只交叉编译，并在主机上运行 `shared.exports`；设备测试由开发者在本机运行（KI-010）。

### 1.6 iOS（T7-IOS-01）

- **预设**：`ios-arm64-release`（真机）、`ios-sim-arm64-debug`（Apple 芯片的 Mac 上的模拟器）；做给应用用的包时是 `ios-package-device`、`ios-package-sim-arm64`、`ios-package-sim-x86_64`（`tools/ios/make_package.py`，指南 `docs/guides/09-ios-app.md`）。Ninja、静态库、最低 iOS 15.0。只能在 macOS 上配置，需要 Xcode。
- **给本机用的工具**：`svgc`、`layoutc` 这些编译期工具要在编译的机器上运行。交叉编译时由 `cmake/LunivectHostTools.cmake` 另配置一棵本机的树来编它们（`LNV_HOST_TOOLS`，默认开），Android 和 iOS 用同一种办法；已经有现成的可以用 `LNV_SVGC`、`LNV_LAYOUTC` 指过去。
- **测试**：`ctest --preset ios-sim-arm64-debug`。CTest 通过 `CMAKE_CROSSCOMPILING_EMULATOR` 调用 `tools/ios/sim_run.py`，它用 `xcrun simctl spawn` 在开着的模拟器里运行程序，返回退出码。先开模拟器：`python3 tools/ios/simulators.py boot iphone`，把它打印的 `LNV_IOS_SIMULATOR=…` 放进环境变量。
  - `simctl spawn` 的进程没有 UIKit 的窗口，所以真窗口由 `examples/device-test --self-test` 检查：`tools/ios/device_test.py` 装上它、逐页截图、切到别的 App 再回来。
  - Metal 参考图在模拟器上只在每周那次跑一遍，只作记录：参考图是在 Mac 上画的。
- **真机上由电脑启动自检**：给程序参数 `--self-test`；给不了参数时，先在它的 Documents 里放一个叫 `self-test` 的文件（内容不论），再打开它，文件会被删掉，只算一次。它自己走完九页就退出，不等任何人，一直不熄屏；手机要先解锁。结果在 Documents 的 `lunivect-test.txt`，最后一行是“自检结束：N 处不对”；两分钟没有动静会写停在第几步。模拟器里用 `tools/ios/device_test.py --alone` 走同一条路。
- **安装包**：`tools/ios/package_app.py` 从编好的程序和 `Info.plist` 做出 `.app` 和 `.ipa`，并检查平台、架构、链接的库、文件清单、大小。**不用证书**，只有 `codesign --sign -` 的临时签名；装到真机之前要自己重新签名。
- **CI**：`.github/workflows/ios.yml`，每周一次加手动，不在 PR 的检查里，理由同 `macos.yml`。四个作业同时跑：`device` 出检查程序的安装包，`pages` 走一遍检查程序并截图，`tests` 跑测试，`package` 做出给应用用的包（XCFramework、Swift 包）并用它编两个小程序；手动启动时 `-f what=device`（或 `pages`、`tests`、`package`）只跑一个。GitHub 的 Mac 等 15 分钟没有就取消，最后的 “What became of each” 会写明是“没有机器”还是“没过”。

## 2. 测试体系

| 类型 | 位置 | 运行时机 | 说明 |
|---|---|---|---|
| 单元测试 | `tests/unit/` | 每次提交 | 自带极简测试框架（C），无第三方依赖 |
| 一致性测试 | `tests/conformance/` | 每次提交 | 平台/GPU 后端行为一致性 |
| Golden 图像 | `tests/golden/` | 每次提交（WARP/lavapipe）+ 夜间（真实 GPU） | 见跨平台文档 §6 |
| 配置组合 | `tests/configs/` | 每次提交 | 最小模块组合独立编译运行（模块文档 §3） |
| 嵌入测试 | `tests/embed/` | 每次提交 | D3D11/Vulkan 宿主状态契约 |
| 合并发行版 | `tests/amalgamation/` | 每次提交 | 生成→C17/C++17 编译→运行测试 |
| Fuzz | `tests/fuzz/` | 每次提交 60 秒冒烟；夜间每目标 ≥ 1 小时 | 语料库入库 |
| 基准 | `benchmarks/` | 夜间 + 发布前 | 见性能基准规范 |
| 长稳 | `tests/soak/` | 每周 | 8–24 小时运行，监控工作集斜率、句柄数、GPU 内存 |
| UI 自动化 | `tests/ui/` | 每次提交 | 基于 Inspect 接口的脚本化交互 |

测试结果报告：JUnit XML + 人类可读摘要；**禁止**手工编辑结果；失败的测试不得通过跳过来"变绿"，跳过必须附任务编号。

## 3. 静态分析与安全工具

- clang-tidy（规则集入库）、MSVC `/analyze`（Windows CI）、`include-what-you-use`（夜间，可选）。
- 自定义检查：①模块越界 include；②依赖图无环；③`TODO` 必须带任务编号；④公共头文件 ABI 快照对比（`abi-dumper`/`libabigail` 或自研头文件结构比较，Stable 模块变化即失败）；⑤音频实时路径禁用符号检查。
- 依赖审计：`MANIFEST.json` 中每个依赖对照 OSV 数据库（夜间）。

## 4. CI 矩阵（Phase 1）

| Runner | 配置 | GPU |
|---|---|---|
| Windows x64 | MSVC Debug/Release、clang-cl ASan | WARP（D3D11）、lavapipe（Vulkan，注册到 `HKLM\SOFTWARE\Khronos\Vulkan\Drivers`） |
| Linux x64 | gcc Release、clang ASan+UBSan、clang TSan、clang Fuzz。写代码时只想跑几组测试（含窗口测试，也能在 ASan、TSan 下跑），手动运行 `linux.yml`，几分钟出结果，用法在文件开头 | lavapipe |
| macOS arm64 | `macos.yml`：AppleClang Debug、Release，MSL 编译。**不在 PR 上运行**：每周在 `main` 上跑一次；改到 macOS 代码的分支、每个大进度之后和发布之前手动运行 `gh workflow run macos.yml --ref <分支>`（`docs/decisions/2026-12-23-macos-not-on-pull-requests.md`） | Metal（Apple Paravirtual device） |
| Windows ARM64 | `windows-arm.yml`，在 `windows-11-arm` 上。PR：MSVC Release 加核心几组（没有单文件版、基准、fuzz 的种子、真窗口的、示例）；每周：MSVC Release、MSVC Debug、clang-cl 三种整套；大进度之后手动 `gh workflow run windows-arm.yml --ref <分支>`（只有 MSVC Release），`-f builds=all` 是三种。只跑几组：`-f some="lnv_audio_tests audio.clock."`，`-f times=300` 连跑 300 遍 | WARP（D3D11、D3D12）。没有 Vulkan 驱动 |
| 长稳 | `soak.yml`（`tests/soak/`）：每周 Windows、Linux、macOS 各 4 分钟；一小时以上手动 `-f minutes=90` | 软件渲染；macOS 是虚拟的 Apple GPU |
| Android | NDK r30（LTS，2026-12 核验）交叉编译 arm64 Debug/Release（Release 含 `liblunivect.so`），主机上运行 `shared.exports`；设备测试在开发机上用 `ctest --preset android-arm64-*` 运行（§1.5），尚无自托管设备 runner | 设备 GPU |
| 自托管 Windows（RTX 4070 Laptop） | 夜间真实 GPU Golden + 基准 | NVIDIA |

**合并（`.github/workflows/merge-on-green.yml`，DECISIONS.md 2026-12-03）**：
- 打了 `merge-on-green` 标签的 PR，在头提交的全部检查通过后由工作流合并，并删除分支。
- 触发时机：CI 或 CodeQL 跑完时，以及加上标签时。还有检查在排队或运行就不合并，等下一个工作流跑完再判断。
- 合并后，工作流在 main 上补跑该 PR 跑过的工作流，因为用工作流令牌合并不会触发 push 工作流。main 上的这次运行失败时没有人会被自动通知，要看 Actions 页面。
- 判断规则在 `tools/ci/merge_on_green.py`，自测 `test_merge_on_green.py` 在“Repository checks”任务里运行。
- 不用 GitHub 自带的自动合并：它只等“必需检查”，私有仓库在免费套餐下设置不了必需检查。

官方当前 LTS 为 r30（`ndkVersion "30.0.16248370"`，来源 <https://developer.android.com/ndk/downloads>）。Phase 1 统一锁定 r30，配置时检查版本（§1.5）。

## 5. 版本与兼容性

- 语义化版本。`0.y.z` 阶段：`y` 增加可破坏 API；`1.0` 后主版本才能破坏 Stable API/ABI。
- 模块稳定性等级：`Experimental`（可随时变）、`Stable`（遵守 semver）、`Deprecated`（至少保留一个次版本）。
- ABI 规则（Stable 模块）：结构体只能在末尾追加字段（依赖 `size` 首字段）；枚举只追加；不改函数签名；不删导出符号。

## 6. 发布产物

| 产物 | 内容 |
|---|---|
| SDK（每平台） | 头文件、静态库与动态库、CMake 包配置、工具（`lunivect`、`layoutc`、`shaderc`）、指南和 API 参考、指南引用到的 `examples/`（由 `tools/sdk/package_sdk.py` 收集，引用了却没有就报错）、`THIRD_PARTY_NOTICES.txt`、SBOM |
| 合并发行版 | 见 Context/嵌入文档 §5.1 |
| 源码包 | 完整源码 + 第三方源码 |
| Studio | 安装包/便携包（Windows 签名、macOS 公证在 Phase 8 处理） |
| 校验 | 每个文件 SHA-256；签名方案（Sigstore/minisign）在 Phase 8 用 ADR 决定 |

## 7. 可复现构建与 SBOM

- MSVC `/Brepro`；clang/gcc `-ffile-prefix-map=<src>=.`；不嵌入构建时间（或使用 `SOURCE_DATE_EPOCH`）。
- CI 中对同一提交构建两次并比较 Release 产物哈希（Linux 先行，Windows 随后）。
- SBOM：由 `MANIFEST.json` + 实际启用模块生成 SPDX 2.3 JSON，随 SDK 与应用打包工具（`lunivect pack`）输出。应用打包时 SBOM 只包含实际链接的组件。

## 8. 命令行工具 `lunivect`

| 命令 | 行为 |
|---|---|
| `lunivect new <name> [--template app|embed-d3d11|game2d]` | 生成工程（CMakeLists、main.c、main.lnvl、AGENTS.md 片段） |
| `lunivect build [--preset]` / `run` / `test` | 调用 CMake 预设；输出统一摘要 |
| `lunivect bench <suite>` | 运行基准并按规范输出报告 |
| `lunivect studio [project]` | 启动 Studio |
| `lunivect layoutc <in.lnvl> -o <out.lnvlb|out.c>` | 布局编译 |
| `lunivect pack` | 收集可执行文件、资源、许可证声明、SBOM；检查 LGPL 组件是否以动态库形式随附 |
| `lunivect doctor` | 检查编译器、CMake、着色器工具、GPU 与驱动、Vulkan 运行时、平台 SDK 版本；输出可复制的诊断 |

CLI 用 C 编写并基于 Lunivect Core（自身可单文件分发，不依赖 Python）。仓库维护脚本（合并发行版生成、依赖校验）可以使用 Python 3，但**用户侧工具链不依赖 Python**。
