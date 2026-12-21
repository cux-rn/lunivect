# 交接：#356 遗留跟进（交换链延迟销毁后再发送确认）

- **日期**：2026-12-21
- **分支**：`neon/T7-AND-01-followup-356-retire-ack`（基线 `origin/main` `78034d4ba`）
- **依据**：PR #356 审查遗留项（第 033 轮通知）

## 改动范围

1. `src/app/app.c`：
   - 新增 `sc_retire_pending`、`pending_surface_ack`、`pending_bg_ack` 状态位，以及 `lnv_app_maybe_ack_sync_` / `lnv_app_flush_deferred_retires_` 辅助函数。
   - `lnv_app_retire_swapchain_` 在 `app->in_frame` 为真时不再跳过确认也不提前发出 `SURFACE_DESTROYED` / `DID_ENTER_BACKGROUND` 同步确认，而是标记 `sc_retire_pending = true` 暂存确认；待 `app->in_frame = false;` 后（以及 `lnv_window_free_` 清理期间）真正完成交换链销毁，再补发确认。
   - 提供测试专用钩子（`*_for_test_`）验证帧内触发 `SURFACE_DESTROYED` 时的延迟销毁与确认时序。
2. `tests/app/test_app.c`：
   - 新增 `conformance.app.deferred_swapchain_retire_acks_after_destroy`，验证帧内收到 `SURFACE_DESTROYED` 时不会提前发出确认，而在离开帧并完成交换链销毁后准确确认一次。

## 验证结果

- `win-msvc-debug` & `win-clang-debug`（LLVM 21.1.0）：`conformance.app.deferred_swapchain_retire_acks_after_destroy` **1/1 通过**、`lnv_all_cpp_unity` 编译通过。
