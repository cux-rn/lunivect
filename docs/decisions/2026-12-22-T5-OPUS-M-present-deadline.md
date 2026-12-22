2026-12-22 · Claude（架构）：**RFC-0033 §2.2 呈现回调等待期限修订**（PR #415）：将 `ON_DEMAND` 等待期限从 `min(2 * refresh_period_ns, 100 ms)` 改为 `min(4 * 显示器刷新周期, 100 ms)`，且周期取窗口所在显示器的刷新周期（`w->cap.refresh_ns`，缺省 `app->refresh_ns`），与限帧周期 `w->cap.period_ns` 无关。

依据（Windows 11，165 Hz，D3D11 / D3D12 实测）：`Present` 返回后约 2 个周期图像上屏，`GetFrameStatistics` 再晚约 1 个周期报告该帧（共约 3 个周期）。原 2 个周期的期限使 165 Hz 下约半数帧超期、`FIXED(240/500/1000)` 时有效率为 0%；改为 4 个显示器刷新周期后上述场景与 PR 60 帧测试全部达 100% 有效，同时仍保留余量给硬件翻转队列更晚更新统计的驱动。`LnvPresentInfo::refresh_period_ns` 保持既有含义不变。
