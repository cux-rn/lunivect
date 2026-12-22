# 2026-12-22 — T5-OPUS-M 第 2a 部分：呈现回调公共 API 与有序队列（RFC-0033 §2.2）

- **分支**：`neon/T5-OPUS-M-part2-present-cb`（叠在 PR `#413` `cc5ffd763` 之上，目标分支 `neon/T5-OPUS-M-part1-frame-cap`）
- **状态**：`in progress`（已实现 RFC-0033 §2.2 公共 API、同步 `-1` 路径与 64 项有界有序队列基础；硬件延迟时间戳反馈需先定案 `gpu.h` / `backend/gpu.h` 接口，见下方待架构决定）

## 本 PR 实现范围

1. **`include/lunivect/app.h`**（`@stability experimental`，完全按已 Accepted 的 `RFC-0033 §2.2`）：
   - `LnvPresentInfoFlags`（`LNV_PRESENT_INFO_DISPLAY_TIME_VALID`、`LNV_PRESENT_INFO_DROPPED`）
   - `LnvPresentInfo`（48 字节无填充，配 `LNV_STATIC_ASSERT` 校验 `sizeof == 48` 及全部字段 `offsetof`）
   - `LnvPresentCallback` 与 `lnv_window_set_present_callback`
2. **`src/app/app_internal.h`、`src/app/app.c`**：
   - 回调注册/清除与线程/空指针/已销毁校验（`LNV_ERR_INVALID_ARGUMENT`、`LNV_ERR_PRECONDITION`、`LNV_ERR_WRONG_THREAD`）。
   - 未注册回调时热路径仅做一次 `if (w->present_cb != NULL)` 检查，零额外分配、零额外唤醒。
   - 在 `lnv_app_render_` 结束 `lnv_gpu_end_frame` 与 `lnv_app_flush_deferred_retires_`（`app->in_frame == false`）后、`acquired && !w->dead && r == LNV_OK` 时调用一次回调（`frame_number` 与 `LnvFrameStats` 一致，`actual_display_ns = -1`、`flags = 0`），经 `app->depth++`/`--` 遵循延迟销毁规则；`lnv_window_free_` 立即清空回调指针。
   - 抽离并单测 `LnvAppPresentQueue_`（64 项有界环形队列）：乱序反馈按 `frame_number` 升序单次送达、负数时间戳清除 `DISPLAY_TIME_VALID`、`ON_DEMAND` 空闲等待上限 `min(2 * refresh, 100 ms)`、溢出丢弃最老硬件时间戳并以 `-1` 保序补发。
3. **测试（`tests/app/test_app.c`）**：
   - `app.args.present_callback_layout_and_queue`
   - `conformance.app.present_callback_api_and_reentrancy`
4. **生成文件**：重新运行 `api_reference.py` 与 `metagen.py`。

## 待架构决定（Part 2b 硬件延迟时间戳，依 `AGENTS.md` §3.7 停下询问）

`RFC-0033 §2.2` 的 `lnv_window_set_present_callback` 位于 `Lunivect::App`，但 `include/lunivect/gpu.h` 与 `include/lunivect/backend/gpu.h` 目前没有任何交换链呈现反馈接口（`src/app` 不能直接引用 `src/gpu/` 内部头，且共享库导出须标注 `LNV_API`）。因此本 PR 按 §2.2 契约先行交付无延迟反馈路径（`actual_display_ns = -1`）与有序队列基础，请审定以下最小 `@stability experimental` `gpu.h` / `backend/gpu.h` 提案后再做 Part 2b（DXGI `GetFrameStatistics`、Metal `addPresentedHandler`、Vulkan `VK_EXT_present_timing`）：

- `LnvGpuPresentFeedback { uint64_t present_id; int64_t actual_display_ns; uint32_t flags; uint32_t reserved; }`
- `lnv_gpu_swapchain_set_present_feedback(LnvGpuSwapchain *sc, bool enabled)`（默认关，零开销）
- `lnv_gpu_swapchain_poll_present_feedback(LnvGpuSwapchain *sc, LnvGpuPresentFeedback *out, uint32_t cap, uint32_t *out_count)`（对应 `backend/gpu.h` 可选槽位，不支持的后端返回 `LNV_ERR_UNSUPPORTED` 或 0 项）
