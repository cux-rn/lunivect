# 交接：T5-OPUS-M 第 1 部分（RFC-0033 每窗口帧率上限）

- **日期**：2026-12-22
- **分支**：`neon/T5-OPUS-M-part1-frame-cap`（叠在 PR `#411` `6ce746be2` 之上，目标分支 `neon/T5-PERF-07-win32-timer`；`#411` 合入后由合并脚本改回 `main`）
- **状态**：`in progress`（本地 Windows 验证完成，待 CI 与审查）

## 范围与改动

严格按已 Accepted 的 `docs/rfc/0033-frame-pacing-and-pipeline-cache.md`（PR `#405`）§2.1、§3.1、§3.2、§5 与 §7 实现**每窗口帧率上限**（不含第 2 部分的 `LnvPresentCallback` 呈现回调）：

1. **`include/lunivect/app.h`**（`@stability experimental`）：
   - 新增 `LnvFrameRateCapMode`（`LNV_FRAME_RATE_CAP_NONE = 0u`、`LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY = 1u`、`LNV_FRAME_RATE_CAP_FIXED = 2u`）。
   - `LnvWindowDesc` 尾部追加 `frame_rate_cap_mode`、`frame_rate_cap_fps`（经 `LNV_DESC_HAS` 读取；`lnv_window_desc_default()` 置为 `NONE` / `0.0f`）。
   - 新增 `LNV_API LnvResult lnv_window_set_frame_rate_cap(LnvWindow *window, LnvFrameRateCapMode mode, float fps)` 与 `LNV_API LnvResult lnv_window_frame_rate_cap(const LnvWindow *window, LnvFrameRateCapMode *out_mode, float *out_fps)`，注明 `OQ-1 = A` 行为（`FIFO` 非整除目标按预测上屏时间吸附最近 vblank，不改变交换链 `present_mode`）。
2. **`src/app/app_internal.h`、`src/app/app.c`**：
   - 抽离纯虚拟时钟调度器（`lnv_app_frame_cap_period_ns_`、`lnv_app_frame_cap_validate_`、`lnv_app_frame_cap_check_`、`lnv_app_frame_cap_commit_`）。
   - `FIFO` 使用预测上屏时间 `t + refresh_ns >= next_target_ns - refresh_ns / 2` 对齐 vblank；`MAILBOX`/`IMMEDIATE` 按精确 `period_ns` 推进；落后超 1 周期重锚定避免补帧风暴。
   - 推迟判定在 `swapchain_wait` 和输入采样之前；`LnvAppFrame::present_time_ns` 与 UI 更新使用同一目标上屏时间；`lnv_app_poll` 跳过未到期窗口且绝不睡眠；`lnv_app_live_resize_` 不限帧。
   - 默认 `LNV_FRAME_RATE_CAP_NONE` 零额外开销（不读时钟、不设额外超时）；多窗口中未到期窗口不阻塞其他窗口，睡眠超时取所有被推迟窗口的最小到期时间。
   - `FOLLOW_DISPLAY` / `FIXED` 刷新周期按 `lnv_platform_window_display_id` 查询对应显示器（查询不到回退 60 Hz）；在 `LNV_EVENT_DISPLAYS_CHANGED`、`LNV_EVENT_WINDOW_MOVED`、`LNV_EVENT_WINDOW_SCALE_CHANGED` 时刷新（注：仓库 `event.h` 无 `LNV_EVENT_WINDOW_DISPLAY_CHANGED` 单独事件，由上述三个现有事件覆盖）。
3. **测试（`tests/app/test_app.c`）**：
   - `app.args.frame_rate_cap_virtual_clock`：±1 ms 确定性抖动下各运行 10,000 帧验证 `120 → 60`（严格 2 vblank）、`120 → 30`（严格 4 vblank）、`120 → 90`（`OQ-1 = A`，严格 1–2 vblank）、`144 → 60`（严格 2–3 vblank）、非 `FIFO` 精确无漂移及卡顿重锚定。
   - `conformance.app.frame_rate_cap_api_and_behavior`：尾字段校验与默认、`INVALID_ARGUMENT` 不改状态、`mode != FIXED` 忽略 `fps`、`LNV_EVENT_DISPLAYS_CHANGED` 刷新、`lnv_app_poll` 不睡眠且跳过未到期帧、回调内销毁后返回 `LNV_ERR_PRECONDITION`。
4. **生成文件**：重新运行 `tools/docs/api_reference.py` 与 `tools/metagen/metagen.py`（`SKILL.md`、`docs/api/reference/README.md`、`docs/api/reference/app.md`、`llms-full.txt`、`schemas/api.schema.json`）。

## 验证结果（Windows 11, `win-msvc-debug`, `lnv_app_tests.exe`）

- `app.args`：**7 tests, 0 failed**
  - `fcap_fifo: 120Hz -> 60fps frames=10000 avg=60.000fps`
  - `fcap_fifo: 120Hz -> 30fps frames=10000 avg=30.000fps`
  - `fcap_fifo: 120Hz -> 90fps frames=10000 avg=90.000fps`
  - `fcap_fifo: 144Hz -> 60fps frames=10000 avg=59.999fps`
- `conformance.app.frame_rate_cap_api_and_behavior`：**PASS**
- `conformance.app.modes_requests_animation`：**PASS**
- `conformance.app.idle_sleeps`：**PASS**（`idle 501 ms: 1 wake-ups, 0 frames`）
- `check_abi.py --check`：**PASS**（`719 baseline functions, 1070 baseline constants, 286 experimental types (0 back-references)`）
- 完整 `check_repo.py`（带 `LNV_DXC` + `LNV_SPIRV_CROSS`）：**PASS**（`Repository checks passed.`）

## 备注与未测项

- 未在本 PR 实现 `LnvPresentCallback` 呈现回调（`T5-OPUS-M` 第 2 部分）。
- **macOS 短等待与高刷真机**：macOS CI 虚拟机短时等待约 9 ms 下限（`KI-1115`），高刷新率 Mac 上限帧是否均匀 **未在真机测试**；后续 `T5-OPUS-M` / `RFC-0033` 需考虑最后几毫秒不能仅靠 `lnv_platform_wait_event`。
- 注：RFC-0033 §2.1 文字中提到的 `LNV_EVENT_WINDOW_DISPLAY_CHANGED` 在 `include/lunivect/core/event.h` 中不存在，实际在 `LNV_EVENT_DISPLAYS_CHANGED`、`LNV_EVENT_WINDOW_MOVED` 与 `LNV_EVENT_WINDOW_SCALE_CHANGED` 时刷新对应显示器刷新率。

## Round 067 审查修复

1. **动画自旋修复（`src/app/app.c` `lnv_app_earliest_ui_deadline_`）**：某个 UI 所有者名下所有待画可见窗口均被 `cap_deferred` 推迟时，返回最早 `cap_wake_ns` 而非 `0`（同步覆盖 `ui_retry_ns > 0` 与 `dl < earliest_cap_wake` 分支）。
   - `conformance.app.frame_rate_cap_ui_no_spin`（WSL 无头 Xvfb，`FIXED 10 fps` + 连续动画）：修复前 `elapsed=500ms frames=5 wakeups=197265`（FAIL）；修复后 `elapsed=501ms frames=5 wakeups=6`（PASS）。
   - `conformance.app.frame_rate_cap_main_capped_aux_uncapped`（主窗 `FIXED 2 fps`、浮动辅窗不限帧）：修复后 `total_frames=177 main_in_ring=1 aux_in_ring=63`（PASS）。
2. **`FIFO` 刷新率整数倍吸附（`src/app/app.c` `lnv_app_frame_cap_effective_period_`、`include/lunivect/app.h`）**：`FIFO` 下 `k = round(period / refresh)` 且 `|period - k * refresh| <= 1% * period` 时锁到 `k * refresh`；`k == 1` 时不推迟、交由交换链限速。
   - `app.args.frame_rate_cap_virtual_clock`（Windows Debug，20,000 帧）：
     - 修复前：无抖动 4 组 `bad=20 / 20 / 40 / 40`；±1 ms 抖动 4 组 `bad=20 / 20 / 1620 / 798`（FAIL）。
     - 修复后：无抖动与 ±1 ms 抖动全部 8 组 `19999/19999`、`bad=0`（PASS）。
3. **同步 `#411`（`95e51f369`）**：合入 `KI-1115`、macOS 等待阈值调整及 `raw_input` / `timer_resolution_and_wait` 测试修复。

## Round 068 审查修复

1. **根因证实**：在 WSL 无头 Xvfb 中用 `g_app_mock_prefs_.reduced_motion = true` 复现 `win-clang-debug` 失败：
   - `frame_rate_cap_ui_no_spin`：`[prove] reduced_motion=1` → `ui_cap_no_spin: elapsed=500ms frames=1 wakeups=2`（FAIL，与 CI 完全一致）。
   - `frame_rate_cap_main_capped_aux_uncapped`：`[prove] reduced_motion=1` → `total_frames=192 main_in_ring=1 aux_in_ring=63`（证实主窗被推迟时辅窗仍在无动画下重复重绘）。
2. **修复测试**：两个新增 UI 限帧测试改用 `fx_init_pure_ui_fixed_motion_`（设置 `d.prefs_flags = LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION`），消除宿主动画设置依赖；排查 `tests/app/` 无其他测试调用 `lnv_node_animate` / `lnv_anim_*`。
3. **登记新发现问题**（按审查意见本 PR 不改产品代码）：
   - `docs/known-issues/KI-1116.md`：主窗限帧被推迟期间，无动画的未限帧浮动辅窗仍因共享 `lnv_ui_needs_frame` 重复重绘。
   - `docs/known-issues/KI-1117.md`：主窗限帧与未限帧辅窗并存或切换限帧时，共享 `ui_present_ns` 可能回退最多约半个刷新周期导致 `lnv_ui_begin_frame: time_ns must be non-decreasing`——**已在 Round 069 修复**（`lnv_app_clamp_ui_time_ns_` 单点取 `max(last_ui_time_ns, present_time_ns)`）。

## Round 069 审查修复

- **`KI-1117` 修复（`src/app/app.c`、`src/app/app_internal.h`）**：`LnvWindow::last_ui_time_ns` + `lnv_app_clamp_ui_time_ns_` 在 `lnv_app_update_ui_` 单点保证同一 `LnvUi` 的 `time_ns` 单调不减；更正 `KI-1117.md` 根因并标为 `fixed`。
- **验证（WSL 无头 Xvfb）**：`frame_rate_cap_ui_no_spin`（`frames=5 wakeups=6`）、`frame_rate_cap_main_capped_aux_uncapped`（`total_frames=191 errors=0`）、`frame_rate_cap_virtual_clock`（8 组 `bad=0`）、`frame_rate_cap_toggle_monotonic_ui_time`（`raw_back=-4166664ns final_op=0.500`）全部通过。
