# 2026-12-22 — T5-OPUS-M 第 2 部分：呈现回调与交换链呈现反馈（RFC-0033 §2.2 / §2.3）

- **分支**：`neon/T5-OPUS-M-part2-present-cb`（目标分支 `neon/T5-OPUS-M-part1-frame-cap`，已合入 `#413` `4a7fd007e` 与 `#411` `adc8fc882`）
- **状态**：`in progress`（Windows D3D11 / D3D12 真实窗口与 DirectComposition 实测通过；Metal 与 Vulkan 设备路径待 macOS CI / 后续立项，见下方说明）

## 本 PR 实现范围

1. **应用层呈现回调（`include/lunivect/app.h`、`src/app/app_internal.h`、`src/app/app.c`，RFC-0033 §2.2）**：
   - `LnvPresentInfoFlags`（`LNV_PRESENT_INFO_DISPLAY_TIME_VALID`、`LNV_PRESENT_INFO_DROPPED`）、48 字节无填充 `LnvPresentInfo`（静态断言校验）、`LnvPresentCallback`、`lnv_window_set_present_callback`。
   - 64 项有界有序队列 `LnvAppPresentQueue_`：按 `sc_present` 关联交换链计数；实现早帧补发规则（收到第 `N` 次呈现的反馈即立刻以 `actual_display_ns = -1` 补发序号 `< N` 的未完成帧）；`ON_DEMAND` 有待决项时将 `wait_event` 超时封顶为 `min(2 * refresh, 100 ms)`；未注册回调时热路径仅做 `if (w->present_cb != NULL)` 检查，零额外唤醒。
   - 回调经 `app->depth++`/`--` 遵循延迟销毁规则；`lnv_window_free_` 清空回调与待决队列；`lnv_app_retire_swapchain_` 在销毁交换链前按 `-1` 排空待决项。
2. **交换链呈现反馈公共 API 与 SPI（`include/lunivect/gpu.h`、`include/lunivect/backend/gpu.h`、`src/gpu/common/`，RFC-0033 §2.3，Claude 2026-12-22 审定）**：
   - `LNV_GPU_PRESENT_FEEDBACK_DROPPED`、`LnvGpuPresentFeedback`（24 字节无填充数组元素）、`lnv_gpu_swapchain_present_count`（`src/gpu/common/swapchain.c` 统一维护，resize 不重置）、`lnv_gpu_swapchain_set_present_feedback`（默认关闭，不支持返回 `LNV_ERR_UNSUPPORTED`）、`lnv_gpu_swapchain_poll_present_feedback`（非阻塞，升序返回个数）。
   - `LnvGpuBackendInterface` 末尾追加可选槽位对（`device.c` 成对校验，`recovery.c` 设备恢复时按原 `present_count` 重新启用）。
3. **后端实现与实测**：
   - **DXGI（`src/gpu/common/dxgi_feedback_win32.h`、`d3d11.c`、`d3d12.c`）**：翻转模型使用 `GetFrameStatistics` + `GetLastPresentCount` + `SyncQPCTime` / `SyncRefreshCount` / `PresentRefreshCount` 换算到 `lnv_time_now_ns` 同域 QPC 时钟，处理 `DXGI_ERROR_FRAME_STATISTICS_DISJOINT`、`ResizeBuffers` 基线重置与 32 位回绕。
   - **Metal（`src/gpu/metal/metal.m`）**：引用计数且带 `pthread_mutex_t` 的 64 项 `LnvMtlFeedbackBox_`（`addPresentedHandler` 块持有引用避免 `swapchain_destroy` 后悬空），`presentedTime <= 0.0` 置 `LNV_GPU_PRESENT_FEEDBACK_DROPPED`，按 `CACurrentMediaTime()` 差值转换至 `lnv_time_now_ns` 域。**未在 macOS 本机测试**（待 macOS CI 编译与验证）。
   - **Vulkan / GLES3（`vulkan.c`、`gles3.c`）**：第一版槽位置 `NULL`，`set_present_feedback(true)` 返回 `LNV_ERR_UNSUPPORTED`。
4. **文档与决定**：
   - `docs/rfc/0033-frame-pacing-and-pipeline-cache.md` 新增 §2.3，并更新 §3.3 的 Windows / Android Vulkan 扩展可用性调查结果（不含设备序列号）。
   - `DECISIONS.md` 追加 2026-12-22 审定记录。
5. **测试（`tests/app/test_app.c`）**：
   - `app.args.present_callback_layout_and_queue`：校验 `LnvPresentInfo`（48 B）与 `LnvGpuPresentFeedback`（24 B）布局、乱序单次送达、早帧补发规则、`DROPPED` 清有效位、64 项溢出补发与 `ON_DEMAND` 等待上限。
   - `conformance.app.present_callback_api_and_reentrancy`：兼容异步硬件反馈与同步 `-1` 路径，验证序号与 `LnvFrameStats` 一致、回调内清除与延迟销毁。
   - `conformance.app.idle_sleeps`：未注册回调时 `idle 501 ms: 1 wake-ups, 0 frames`（零额外唤醒）。
   - `conformance.app.dxgi_present_feedback`（Windows）：D3D11 与 D3D12 真实窗口 60 帧，以及 DirectComposition 透明交换链实测与 `resize` 计数连续性检查。
     - `d3d11`：`hw=1 frames=60 cb=60 valid=27 dropped=0 unknown=33 bad_win=0 nonmono=0 delta=[9.003, 11.910] ms`
     - `d3d11 dcomp`：`set_enabled=LNV_OK polls=15 valid=15`（`resize` 后 `present_count` 保持 `15` → `16`）
     - `d3d12`：`hw=1 frames=60 cb=60 valid=30 dropped=0 unknown=30 bad_win=0 nonmono=0 delta=[8.305, 11.750] ms`
     - `d3d12 dcomp`：`set_enabled=LNV_OK polls=15 valid=15`（`resize` 后 `present_count` 保持 `15` → `16`）

## 未验证与说明

- `src/gpu/metal/metal.m` 的 `LnvMtlFeedbackBox_` 与 `addPresentedHandler` 路径仅静态编写，**未在 macOS 本机测试**，以 macOS CI 编译/测试结果为准。
- Windows CI 若无真实物理显示器，`conformance.app.dxgi_present_feedback` 允许 `valid=0`，但仍校验 `60/60` 回调、序号递增并打印有效计数。
- Vulkan 第一版返回 `LNV_ERR_UNSUPPORTED`；扩展可用性实测见 `RFC-0033 §3.3`（Windows RTX 4070 暴露 `VK_EXT_present_timing` rev 3，Android 13/16 测试机 `libvulkan.so` 静态符号暴露 `VK_GOOGLE_display_timing`）。
