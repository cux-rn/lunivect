# 交接：T5-QA-02 — 降低常规回退探测的 `[error]` 日志噪声

- **日期**：2026-12-21
- **任务**：`T5-QA-02`（落实第 032 轮第 3 项，源自 `#356` 真机启动期日志观察）
- **分支**：`neon/T5-QA-02-quiet-fallback-probes`
- **状态**：`in progress`（Windows MSVC/Clang 与 WSL GCC/Clang ASan 验证通过，待 CI 与审查）

## 改动摘要

1. **`lnv_platform_native_display` 常规探测降级**
   - `src/platform/platform.c`（`:1077-1084`）：当 `platform->be->native_display == NULL`（如 `host` 及尚未接入 `native_display` 的平台后端）时，以 `LNV_LOG_DEBUG` 记录并返回 `LNV_ERR_UNSUPPORTED`，不再调用 `lnv_platform_fail_` 输出 `[error]`。
   - `src/platform/backend_sdl3.c`（`:2327-2333`）：当 SDL3 视频驱动不是 `wayland`（Windows、macOS、Android、X11、`dummy`、`offscreen`）时，以 `LNV_LOG_DEBUG` 记录并返回 `LNV_ERR_UNSUPPORTED`。
   - 核查仓库全部调用方：`lnv_platform_native_display` 仅由 `src/app/app.c:1816`（探测可选的 Wayland `wl_display`）和单元测试调用，均不依赖 `lnv_context_last_error`。
2. **`LNV_GPU_BACKEND_AUTO` 回退探测静默机制**
   - `src/gpu/common/gpu_internal.h`、`src/gpu/common/device.c`：新增模块内部线程局部辅助 `lnv_gpu_set_probe_quiet_`、`lnv_gpu_probe_last_error_` 与 `lnv_gpu_init_fail_`（带 `LNV_PRINTF_FORMAT(3, 4)`）。静默模式下仅将原因写入线程局部缓冲并以 `LNV_LOG_DEBUG` 记录，不触发 `lnv_context_fail` 的 `[error]` 日志。
   - `device.c` Android AUTO 探测 Vulkan（后续回退 GLES3）及桌面 AUTO 探测非末位候选（`i + 1u < count`）时启用静默模式，并在 `LNV_LOG_WARNF` 回退提示中附带 `lnv_gpu_probe_last_error_()`。
   - 末位候选失败（如无可用后端）与显式指定后端失败均保持 `quiet = false`，继续经 `lnv_context_fail` 输出 `[error]` 并设置 `lnv_context_last_error`。
   - 将 `src/gpu/vulkan/vulkan.c`（`lnv_vk_fail_` 及实例/设备枚举、创建与 `finish_init`）、`src/gpu/d3d11/d3d11.c`（`lnv_d3d_fail_`、`finish_init`、`backend_create_`）与 `src/gpu/d3d12/d3d12.c`（`lnv_d12_fail_`、`pick_device_`、`open_device_`、`backend_create_`）中的初始化失败路径统一接入 `lnv_gpu_init_fail_`。
3. **测试**
   - `tests/app/test_app.c`：新增 `conformance.app.startup_no_error_logs`，挂载捕获型 `LnvLogSink` 执行正常 `lnv_app_create` → `lnv_window_create` → `lnv_app_poll` → `lnv_window_destroy` → `lnv_app_destroy`，断言 `LNV_LOG_ERROR` 记录数为 `0`（无显示且设 `LNV_TEST_PLATFORM_OPTIONAL=1` 时跳过）。
   - `tests/gpu/test_gles3.c`：新增 `gpu.gles3.auto_probe_quiet_vs_error`，验证静默探测仅记 `DEBUG` 并捕获回退原因，非静默真实失败仍记 `ERROR` 并写入 `lnv_context_last_error`。
4. **启动路径审计（其他调用点核对）**
   - `src/app/app.c:1775, 1780`（`OleInitialize` MTA/失败）：已使用 `LNV_LOG_WARNF`。
   - `src/app/app.c:1794`（`!caps.windows`）：启动期真实致命错误，保留 `error`。
   - `src/gpu/common/device.c:651, 656, 718`（AUTO 回退通知）：已使用 `LNV_LOG_WARNF`；末位候选失败保留 `error`。
   - `src/platform/backend_sdl3.c:2338, 2427`（`preferred_locales`）、`:2586`（headless `tray_create`）与 `src/platform/tray.c:286, 382, 417, 454`、`src/platform/backend_host.c` 其余可选回调：`lnv_app_create` 不会调用，按调用方显式请求保留原有行为。
5. **新登记已知问题**
   - `docs/known-issues/KI-1000.md`：在 Linux X11 下用 `VK_ICD_FILENAMES=/nonexistent.json` 强制 Vulkan→GLES3 回退时，`lnv_app_create` 本身已无 `[error]` 且返回 `LNV_OK`，但随后的 `lnv_window_create` 报 `GLES3 EGL: eglCreateWindowSurface incompatible with window/format (0x300b)`（`EGL_BAD_NATIVE_WINDOW`），另案排查。

## 验证结果（实测）

- `win-msvc-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：`conformance.app.startup_no_error_logs` 通过、`gpu.gles3.auto_probe_quiet_vs_error` 通过、`platform.host.` 通过、`lnv_all_cpp_unity` 编译通过。
- `win-clang-debug`（`-DLNV_WARNINGS_AS_ERRORS=ON`，含 `-Wformat=2`）：`conformance.app.startup_no_error_logs` 通过、`gpu.gles3.auto_probe_quiet_vs_error` 通过、`lnv_all_cpp_unity` 编译通过。
- WSL `Lunivect-CI` `linux-gcc-release`（`-DLNV_WARNINGS_AS_ERRORS=ON`）：
  - `xvfb-run -a ... SDL_VIDEO_DRIVER=x11 lnv_app_tests --filter conformance.app.startup_no_error_logs`：通过（0 `[error]`）；
  - `gpu.gles3.auto_probe_quiet_vs_error`：通过；
  - `platform.host.`：27/27 通过；
  - `lnv_all_cpp_unity`：编译通过；
  - `SDL_VIDEO_DRIVER=dummy` 下 `lnv_app_create` 本身 0 `[error]`，但 `lnv_window_create` 因 dummy 无原生渲染表面返回 `UNSUPPORTED`（预期行为）；
  - `SDL_VIDEO_DRIVER=x11 VK_ICD_FILENAMES=/nonexistent.json` 下 `lnv_app_create` 0 `[error]`，但 `lnv_window_create` 触发 `KI-1000`（`0x300b`）。
- WSL `Lunivect-CI` `linux-clang-asan`（`-DLNV_WARNINGS_AS_ERRORS=ON`，ASan + UBSan + LSan）：
  - `xvfb-run -a ... SDL_VIDEO_DRIVER=x11 lnv_app_tests --filter conformance.app.startup_no_error_logs`（`detect_leaks=0`）：通过（0 `[error]`）；
  - `gpu.gles3.auto_probe_quiet_vs_error`（`detect_leaks=1`）：通过（零报错零泄漏）。

## 未测试范围

- **macOS Metal** 与 **Android 真机**（本 PR 未在 macOS/Android 上重跑；Android `AUTO`→GLES3 与 `native_display` 路径已通过静态核对和 `device.c` 逻辑修改，待 `#356` 合入后可在平板复测确认启动日志零 `[error]`）。
