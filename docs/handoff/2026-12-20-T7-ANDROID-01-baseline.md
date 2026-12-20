# 交接：2026-12-20 Android 真机测试基线（`T7-ANDROID-01-baseline`）

- 分支：`neon/T7-ANDROID-01-device-test-baseline`
- 范围：`tools/android/adb_run.py`、`tools/android/test_adb_run.py`、`CMakeLists.txt`、`tests/`、`benchmarks/`、`docs/known-issues/KI-021.md`、`docs/known-issues/KI-186.md`、`docs/status/feature-matrix.md`
- 公共 API 变更：无

## 1. 改动内容

1. **Android 交叉运行器扩展与并发隔离（`tools/android/adb_run.py` + `test_adb_run.py`）**：
   - 每次调用使用独立运行目录 `/data/local/tmp/lunivect/runs/<pid>-<rand>/` 存放可执行文件、共享库（`LNV_ANDROID_LIBS`）、文件/目录命令行参数（如 30 个 `fuzz.*.replay` 的语料目录）与相对输出目录 `./golden-out`，退出时自动清理，避免同设备并发进程互相覆盖；
   - 只读测试资产通过内容指纹仓库 `/data/local/tmp/lunivect/assets/.store/` 与原子更新发布到固定设备路径（`assets/golden_ref`、`assets/media_fixtures`、`assets/layout_demo`、`assets/fonts/IBMPlexSans-Regular.ttf`、`assets/image_data`）；除既有 `tests/image/test_image.c` 读取的 `LNV_IMAGE_TEST_DATA` 外，其余路径环境变量仅由宿主机侧 `adb_run.py` 读取，**不转发**给设备端测试进程；
   - 自测 `tools/android/test_adb_run.py` 扩展至 13 项并全绿（含 CMake Android 固定路径 ↔ `adb_run.py` 一致性校验与多进程运行目录隔离测试）。
2. **CMake Android 固定设备路径与硬件 Vulkan 选择**：
   - 将 `CMAKE_CROSSCOMPILING_EMULATOR` 提升至根 `CMakeLists.txt` 的 `if(LNV_BUILD_TESTS)` 块内（覆盖 `tests/`、`tests/amalgamation/` 与 `benchmarks/`，消除 Android 下 `bench.*` 的 `BAD_COMMAND` 并移除 `tests/CMakeLists.txt` 重复定义）；
   - Android 配置期直接在 CMake 中将 `LNV_GOLDEN_REF_DIR`、`LNV_GOLDEN_OUT_DIR`（`./golden-out`）、`LNV_GOLDEN_FONT_PATH`、`LNV_MEDIA_FIXTURES_DIR`、`LNV_LAYOUT_DEMO_DIR`、`LNV_LAYOUT_TEST_FONT_PATH` 与 `LNV_BENCH_FONT_PATH` 设为固定设备路径，测试与基准源码**不读取环境变量作为文件路径**（桌面预设零行为变化）；
   - `bench.render2d` 与 `bench.gallery_ui` 在 Android 上不传 `--software`；`tests/media/`、`tests/render3d/`、`tests/scene3d/`、`tests/ui/widgets/test_video_view.c` 与 `tests/apps/` 在 Android 上允许选用硬件 Vulkan（不强制 `LNV_GPU_DEVICE_SOFTWARE`）。
3. **根因修复 `golden.vulkan.g2d_scene_100`（`KI-186`，未放宽阈值）**：
   - 原因：`tests/golden/golden_game2d.c` 原将 16×16 最近邻瓦片以 24×24（3:2）缩放，像素中心 UV 恰好落在整数纹素边界 `1, 3, 5, 7, 9, 11, 13, 15` 上；Vulkan 规范 §16.8.1 允许不同 `subTexelPrecisionBits` 实现在边界产生 ±1 纹素取整差异，导致 Adreno 750 与 lavapipe 产生 188 个超差像素（阈值 `> 2/255`，允许 64，最大差值 `158/255`）；
   - 修复：引擎不加定向偏移 hack，将测试场景瓦片改为精确 2× 整数像素画缩放（`32.0f × 32.0f`），采样点严格落在 `n ± 0.25` 纹素中心，保留原 ±2/255、0.1% 阈值；同步更新 `d3d11/`、`d3d12/`、`vulkan/` 的 `g2d_scene_100.png` 并肉眼核对；
   - **`metal/g2d_scene_100.png`**：已从本 PR 的 macOS CI run `50598464989`（`macos-clang-debug`）`golden-macos-clang-debug` 制品核对替换（未跨后端代用）。

## 2. 两台 Android 真机全量实测结果（NDK r30，`android-arm64-release`）

| 设备（不含序列号） | 系统 / GPU / Vulkan | 结果 | 详情 |
|---|---|---|---|
| 小米 14 Pro（SM8650） | Android 16 / Adreno 750 / Vulkan 1.3 | **138 / 138 PASSED（100%）** | 含全部 46 个 Vulkan Golden（`g2d_scene_100` 0 超差像素）、Render2D/Render3D/Scene3D/ModelImport、30 个 Fuzz 语料回放、合并发行版（含 `amal.gpu.vulkan`/`amal.render2d.vulkan`）与全部 10 个基准 |
| 小米平板 M2105K81C（SM8250） | Android 13 / Adreno 650 / Vulkan 1.1.128（无 `VK_KHR_dynamic_rendering`） | **126 / 138 PASSED（91%）** | 全部非 Vulkan 项（Core/Text/Audio/Media/Layout/UI/Game2D/Anim/30 Fuzz/非 Vulkan 合并与基准）126/126 通过；失败的 12 项均为 Vulkan 设备项（`cpp.headers`、`golden.vulkan`、`shared.golden.vulkan`、`gpu.vulkan`、`render2d.vulkan`、`render3d.core`、`scene3d.core`、`ext.model_import`、`amal.gpu.vulkan`、`amal.render2d.vulkan`、`bench.render2d`、`bench.gallery_ui`），均如实报 `LNV_ERR_UNSUPPORTED`（为 `T7-GPU-01` GLES 3.0 后端建立清晰基线） |

- ARM Mali 与 Imagination PowerVR 真机**未测试**（已在 `KI-021` 与 `docs/status/feature-matrix.md` 如实标注）。

## 3. 桌面与工具验证

- `python tools/android/test_adb_run.py`（13/13 PASS）
- `python tools/known_issues.py check`
- Windows `win-msvc-debug` / `win-clang-debug`（LLVM 21）与 WSL `Lunivect-CI` `linux-gcc-release` + `check_repo.py`
