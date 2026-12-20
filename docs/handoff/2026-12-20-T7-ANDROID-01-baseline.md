# 交接：2026-12-20 Android 真机测试基线（`T7-ANDROID-01-baseline`）

- 分支：`neon/T7-ANDROID-01-device-test-baseline`
- 范围：`tools/android/adb_run.py`、`tools/android/test_adb_run.py`、`CMakeLists.txt`、`tests/`、`benchmarks/`、`docs/known-issues/KI-021.md`、`docs/known-issues/KI-186.md`、`docs/status/feature-matrix.md`
- 公共 API 变更：无

## 1. 改动内容

1. **Android 交叉运行器扩展（`tools/android/adb_run.py` + `test_adb_run.py`）**：
   - 支持命令行参数中传入的宿主机目录（如 30 个 `fuzz.*.replay` 的语料目录）：自动推送至设备 `/data/local/tmp/lunivect-tests/arg-<N>/` 并改写设备端参数；
   - 支持通过环境变量自动推送测试资产目录与字体文件：`INPUT_DIRS`（`LNV_MEDIA_FIXTURES_DIR`、`LNV_LAYOUT_DEMO_DIR`）与 `INPUT_FILES`（`LNV_GOLDEN_FONT_PATH`、`LNV_LAYOUT_TEST_FONT_PATH`、`LNV_BENCH_FONT_PATH`，同一宿主机字体路径自动去重）；
   - 自测 `tools/android/test_adb_run.py` 扩展至 10 项并全绿。
2. **CMake 与硬编码宿主机路径清理**：
   - 将 `CMAKE_CROSSCOMPILING_EMULATOR` 提升至根 `CMakeLists.txt`（覆盖 `tests/`、`tests/amalgamation/` 与 `benchmarks/`，消除 Android 下 `bench.*` 的 `BAD_COMMAND`）；
   - Android 构建为 `tests/`、`tests/amalgamation/`、`benchmarks/` 统一注入硬件 Vulkan 与资源/字体环境变量，桌面预设零行为变化；`bench.render2d` 与 `bench.gallery_ui` 在 Android 上不传 `--software`；
   - `tests/media/`、`tests/layout/`、`tests/golden/golden_ui.c`、`tests/render3d/`、`tests/scene3d/`、`tests/ui/widgets/test_video_view.c`、`tests/apps/` 与 `benchmarks/ui/bench_gallery_ui.c` 均支持环境变量覆写资源/字体路径，Android 上允许选用硬件 Vulkan（不强制 `LNV_GPU_DEVICE_SOFTWARE`）。
3. **根因修复 `golden.vulkan.g2d_scene_100`（`KI-186`，未放宽阈值）**：
   - 原因：`tests/golden/golden_game2d.c` 原将 16×16 最近邻瓦片以 24×24（3:2）缩放，像素中心 UV 恰好落在整数纹素边界 `1, 3, 5, 7, 9, 11, 13, 15` 上；Vulkan 规范 §16.8.1 允许不同 `subTexelPrecisionBits` 实现在边界产生 ±1 纹素取整差异，导致 Adreno 750 与 lavapipe 相差 755 像素；
   - 修复：引擎不加定向偏移 hack，将测试场景瓦片改为精确 2× 整数像素画缩放（`32.0f × 32.0f`），采样点严格落在 `n ± 0.25` 纹素中心，保留原 ±2/255、0.1% 阈值；同步更新 `d3d11/`、`d3d12/`、`vulkan/` 的 `g2d_scene_100.png` 并肉眼核对；
   - **`metal/g2d_scene_100.png`**：已从本 PR 的 macOS CI run `50598464989`（`macos-clang-debug`）`golden-macos-clang-debug` 制品核对替换（未跨后端代用）。

## 2. 两台 Android 真机全量实测结果（NDK r30，`android-arm64-release`）

| 设备（不含序列号） | 系统 / GPU / Vulkan | 结果 | 详情 |
|---|---|---|---|
| 小米 14 Pro（SM8650） | Android 16 / Adreno 750 / Vulkan 1.3 | **138 / 138 PASSED（100%）** | 含全部 46 个 Vulkan Golden（`g2d_scene_100` 0 超差像素）、Render2D/Render3D/Scene3D/ModelImport、30 个 Fuzz 语料回放、合并发行版（含 `amal.gpu.vulkan`/`amal.render2d.vulkan`）与全部 10 个基准 |
| 小米平板 M2105K81C（SM8250） | Android 13 / Adreno 650 / Vulkan 1.1.128（无 `VK_KHR_dynamic_rendering`） | **126 / 138 PASSED（91%）** | 全部非 Vulkan 项（Core/Text/Audio/Media/Layout/UI/Game2D/Anim/30 Fuzz/非 Vulkan 合并与基准）126/126 通过；失败的 12 项均为 Vulkan 设备项（`cpp.headers`、`golden.vulkan`、`shared.golden.vulkan`、`gpu.vulkan`、`render2d.vulkan`、`render3d.core`、`scene3d.core`、`ext.model_import`、`amal.gpu.vulkan`、`amal.render2d.vulkan`、`bench.render2d`、`bench.gallery_ui`），均如实报 `LNV_ERR_UNSUPPORTED`（为 `T7-GPU-01` GLES 3.0 后端建立清晰基线） |

- ARM Mali 与 Imagination PowerVR 真机**未测试**（已在 `KI-021` 与 `docs/status/feature-matrix.md` 如实标注）。

## 3. 桌面与工具验证

- `python tools/android/test_adb_run.py`（10/10 PASS）
- `python tools/known_issues.py check`
- Windows `win-msvc-debug` / `win-clang-debug`（LLVM 21）与 WSL `Lunivect-CI` `linux-gcc-release` + `check_repo.py`
