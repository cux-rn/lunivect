# 2026-12-22 · T5-QA-silent-skips（消除静默跳过 + `game2d` 多后端 + fuzz/amalgamation 对齐）

- 分支：`neon/T5-QA-silent-skips`（基于 `origin/main` `efc7e681b`，仅推分支，不开 PR；未修改 `.github/workflows/`）
- 状态：`implemented (verified on Windows Clang 21 Debug; Linux/macOS/amalgamation CTest await CI)`

## 改动清单

1. **只允许可选后端（Vulkan / 未设 `LNV_TEST_GLES3_REQUIRED=1` 的 GLES3）在 `LNV_ERR_UNSUPPORTED` 时跳过，其余失败一律判失败**：
   - `tests/render3d/test_render3d.c`（`r3d_fx_init_`）
   - `tests/game2d/test_game2d.c`（`g2d_try_open_backend_`、`g2d_gpu_open_` 及全部 GPU 用例）
   - `tests/media/test_media_player.c`（`mp_create_test_gpu_` 及 `qa_pres_ring_in_flight_no_overwrite` 等 3 处）
   - `tests/media/test_media_video.c`（`win_mf_d3d11_stress`：`LNV_REQUIRE(synth_win_h264_mp4_(wpath))`）
   - `tests/app/test_a11y_win32.cpp`（`lnv_app_create` 失败不再跳过，改 `LNV_REQUIRE(r == LNV_OK)`）
   - `tests/ui/widgets/test_widgets_pro.c`（`ui.pro.b4_w2` 仅 Linux 可选后端 `UNSUPPORTED` 可跳过，其余失败判失败）
   - `tests/gpu/render_fx.c`（Windows 上识别 `LNV_TEST_GLES3_REQUIRED=1`，仅 `LNV_ERR_UNSUPPORTED` 且未要求必测时跳过 GLES3）
2. **`lnv_game2d_tests` 遍历全部已启用后端**（对齐 `lnv_render3d_tests`）：
   - `tests/CMakeLists.txt`：`LNV_TEST_G2D_D3D11`/`D3D12`/`VULKAN`/`METAL`/`GLES3` 由 `if/elseif` 改为独立 `if`。
   - `tests/game2d/test_game2d.c`：`g2d_collect_backends_` 遍历全部已启用后端（Windows 上实际跑通 D3D11 + D3D12）。
3. **fuzz 目标三方一致校验**：
   - `tools/fuzz/run_campaign.py`：补齐 `path_ops`、`single_instance_ipc`（与 `ci.yml` 均为 37 个）。
   - `tools/checks/check_repo.py`：在 `check_fuzz_ci` 中新增对 `tests/CMakeLists.txt`（`LNV_FUZZ_TARGETS`）和 `tools/fuzz/run_campaign.py`（`TARGETS`）与 `ci.yml` 的集合一致性检查。
4. **amalgamation CTest 遗漏**：
   - `tests/amalgamation/CMakeLists.txt`：补入 `undo`（`amal.core.undo`）与 `common`（`amal.gpu.common`）。

## 验证结果（Windows Clang 21 Debug，`D:/LnvBuild/neon/qa-skips`）

- `lnv_game2d_tests.exe game2d.render_and_zero_alloc game2d.assets game2d.assets_refcounts game2d.atlas_oom game2d.atlas_grid_coords game2d.emitter_nonfinite game2d.assets_pak`：**7 tests, 0 failed**（实跑 D3D11 + D3D12，Vulkan 与 GLES3 按 `LNV_ERR_UNSUPPORTED` 跳过）
- `lnv_render3d_tests.exe render3d.`：**25 tests, 0 failed**
- `lnv_media_tests.exe media.player.qa_pres_ring_in_flight_no_overwrite media.video.win_mf_d3d11_stress`：**2 tests, 0 failed**（`rendered=1000 frames (zero_copy_gpu_frames=1000)`）
- `lnv_ui_tests.exe ui.pro.b4_w2`：**1 tests, 0 failed**
- `lnv_a11y_win32_tests.exe`：编译链接通过（未运行以免弹出可见窗口）
- `lnv_gpu_tests.exe`：编译链接通过
- `python tools/checks/check_repo.py`（配齐 `LNV_DXC`/`LNV_SPIRV_CROSS`）：**Repository checks passed.**（三处 fuzz 目标 37/37 完全一致）
- 未测试：Linux / macOS、amalgamation 独立构建运行 `amal.core.undo` / `amal.gpu.common`、可见窗口下的 `lnv_a11y_win32_tests`、以及 `LNV_TEST_GLES3_REQUIRED=1` 在无 GL 3.3 机器上的失败分支。
