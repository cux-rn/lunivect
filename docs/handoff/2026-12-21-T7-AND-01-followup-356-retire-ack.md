# 交接：#356 遗留跟进（交换链延迟销毁后再发送确认）

- **日期**：2026-12-22
- **分支**：`neon/T7-AND-01-followup-356-retire-ack`（基线 `origin/main` `54c9251a4`）
- **依据**：PR #356 审查遗留项与 PR #401 审查（`issuecomment-7935992035`）
- **状态**：`implemented (untested on Android)`（未在 Android 真机上测试；待 Claude 真机复验）

## 改动范围

1. `src/platform/backend_android.c`、`src/platform/platform_internal.h`：
   - 新增 `lnv_platform_android_set_app_owns_acks_(p, true)`（非 Android 为空操作）；`LnvApp` 接管同步确认后，`lnv_and_pump` 不再为 `LnvApp` 执行兜底确认（保留给独立 `LnvPlatform` 调用方）。
   - `lnv_platform_android_ack_sync_` 确认时同步清除 `has_surface_pending_ack` / `has_bg_pending_ack`。
   - `lnv_and_drain_bridge_` 检查 `SURFACE_DESTROYED` 与 `STOP`（`WILL`/`DID_ENTER_BACKGROUND`）的 `lnv_platform_queue_event_` 返回值，入队失败时保留重发状态并在后续排空时重试，避免 `app_owns_acks` 模式下因 OOM 丢确认导致 ANR。
2. `src/app/app.c`、`src/app/app_internal.h`：
   - `lnv_app_create` 在 `lnv_platform_create` 成功后调用 `lnv_platform_android_set_app_owns_acks_(app->platform, true)`。
   - 新增 `lnv_app_find_any_`（含 `dead` 窗口）；`LNV_EVENT_SURFACE_DESTROYED` 在 `lnv_app_handle_event_` 与 `lnv_app_maybe_ack_sync_` 中均使用 `lnv_app_find_any_`，确保回调内已标记 `dead` 的窗口也会先退休交换链（或帧内推迟到帧后）再发送确认。
   - `lnv_app_drain_events_` 在排空事件后也调用 `lnv_app_flush_deferred_retires_`，不依赖下一次 `lnv_app_render_`。
   - 发出 `LNV_EVENT_DID_ENTER_BACKGROUND` 确认前补一次 `lnv_gpu_wait_idle`（设备非 lost 时）。
   - 移除 `lnv_app_set_in_frame_for_test_` 与 `lnv_app_flush_deferred_retires_for_test_`；将 `lnv_app_set_ack_sync_observer_for_test_` 与 `lnv_app_dispatch_event_for_test_` 声明统一放到 `src/app/app_internal.h`。
3. `tests/app/test_app.c`：
   - `conformance.app.deferred_swapchain_retire_acks_after_destroy` 改为在真实 `frame` 回调内派发事件，覆盖 3 个场景：帧内 `SURFACE_DESTROYED`（不销毁窗口）、回调销毁窗口后同批到达 `SURFACE_DESTROYED`、帧内 `SURFACE_DESTROYED` 且事件回调销毁窗口。
4. `docs/known-issues/KI-1110.md`：
   - 登记既有问题：Activity 被销毁而进程仍在时，主线程因 `LnvApp` 未退出 `LNV_EVENT_TERMINATING` 而永久卡死在 `pthread_join`。

## 修复前失败输出（CONTRIBUTING §4.1）

- `win-msvc-debug` `lnv_app_tests.exe`（修复前）：
  - `FAIL conformance.app.deferred_swapchain_retire_acks_after_destroy (tests/app/test_app.c:4268): !g_retire_ack_spy_.saw_sc_alive_on_ack`
  - `FAIL conformance.app.deferred_swapchain_retire_acks_after_destroy (tests/app/test_app.c:4283): g_retire_ack_spy_.surf_acks_in_frame == 0u (1 vs 0)`
  - `FAIL conformance.app.deferred_swapchain_retire_acks_after_destroy (tests/app/test_app.c:4286): !g_retire_ack_spy_.saw_sc_alive_on_ack`
