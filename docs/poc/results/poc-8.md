# PoC-8 结论：Windows 独立 Raw Input 线程精确输入时间戳与音游时间链路

> 任务：`T4-POC-01`（`docs/tasks/phase4-taskbook.md` §3.1、`docs/poc/01-poc-plan.md`、`ADR-0004` 决策 7）· 日期：2026-12-10 · 执行：Neon
> 源码：`poc/8-raw-input/poc8_raw_input.cpp`（实验代码，不被 `src/` 引用或复制）
> 原始数据：`poc/8-raw-input/data/local_win11.json`

---

## 1. 测试环境与方法

- **环境**：Windows 11 x64（10.0.26300），构建：`win-msvc-release`（MSVC 19.44，`/W4 /WX`；另经 `win-clang-debug` `-Wpedantic -Werror` 编过）。
- **架构对比**：
  - **独立 Raw Input 线程**：`THREAD_PRIORITY_TIME_CRITICAL` 线程创建 `HWND_MESSAGE` 窗口，注册 `RIDEV_INPUTSINK` 键盘设备（`usUsagePage = 0x01, usUsage = 0x06`），`WM_INPUT` 到达时第一时间采集 `QueryPerformanceCounter` 并写入无锁 2048 槽 SPSC 环（零堆分配、零互斥锁）；
  - **主线程消息循环**：主线程创建前景窗口，在 `WM_KEYDOWN` 回调内记录主线程到达 QPC 时间戳与 `GetMessageTime()`；
  - **注入方式**：后台高优先级注入线程以 15 ms 间隔通过 `SendInput` 注入 150 次 `VK_F20` 按下/释放事件，注入前即时记录真值 `t_inject_ns`。
- **场景**：
  1. `smooth_240hz`：主线程以约 240 Hz（`Sleep(4)` + `timeBeginPeriod(1)`）平滑轮询；
  2. `stalled_30_50ms`：主线程每 3 帧人为卡顿 30 / 40 / 50 ms，模拟着色器编译、大布局重排或 OS 调度抖动。
- **未覆盖项（`manual`）**：真实 1000 Hz 轮询率硬件键盘抖动实测，以及外部光电传感器 + 麦克风端到端输入到显示（present-to-photon）延迟测量均标注为 `manual (待负责人实机测量)`，不在本次 `SendInput` 注入测试范围内。

---

## 2. 实测结果（Windows 11，`SendInput` 注入，每场景 n = 150）

| 场景 | 接收数 / 丢弃 / 单调 | 独立 Raw Input 线程延迟 P50 / P95 / P99 / Max（ms） | 主线程 `WM_KEYDOWN` 延迟 P50 / P95 / P99 / Max（ms） | 离线音频时钟判定误差 P50 / P99 / Max（ms） | 60/144/240 Hz 音符位置误差（px） |
|---|---|---|---|---|---|
| `smooth_240hz` | 150/150 · drop=0 · 单调 | **0.259 / 0.643 / 1.239 / 1.874** | 3.003 / 4.879 / 5.208 / 6.169 | **0.276 / 1.293 / 1.738** | 0.000000 |
| `stalled_30_50ms` | 150/150 · drop=0 · 单调 | **0.198 / 0.562 / 1.326 / 1.524** | 14.990 / 41.467 / **49.020 / 50.990** | **0.228 / 1.230 / 1.476** | 0.000000 |

---

## 3. 结论与对 `RFC-0018` / `T4-PLAT-04` 的建议

1. **证实 `ADR-0004` 决策 7 的必要性**：
   - 即使在平滑 240 Hz 场景，主线程事件到达延迟 P99 也达 **5.21 ms**（受帧轮询周期限制，60 Hz 下会放大至 ~16.7 ms）；
   - 一旦主线程出现 30–50 ms 卡顿，主线程到达延迟 P99 飙升至 **49.02 ms**（最大 **50.99 ms**），直接击穿音游 ±20 ms Perfect 判定窗口；
   - 独立 Raw Input 线程在 30–50 ms 主线程卡顿期间保持 **P50 = 0.198 ms、P99 = 1.326 ms、0 丢弃、严格单调**，完全不受主线程阻塞影响。
2. **时钟域与防重复边界（供 `RFC-0018` 定稿参考）**：
   - 独立 Raw Input 线程直接取 `QueryPerformanceCounter` 并映射到与 `lnv_time_now_ns()` 同一单调时钟域，避免 `GetMessageTime()` 粗粒度（15.6 ms / 1 ms）及 49.7 天回绕问题；
   - 使用 `RIDEV_INPUTSINK` 时在窗口失焦期间也会收到系统按键，因此 `RFC-0018` 需明确“仅窗口拥有前景焦点时消费”或由 `RIDEV` 不带 `INPUTSINK` 绑定应用前台焦点，避免后台误触；
   - Raw Input 通道应与 SDL3 常规 `WM_KEYDOWN` 文本/UI 事件清晰解耦（按需开启，不影响普通 UI 与 IME 组合输入），并规定 SPSC 环容量上限与溢出计数上报策略。
3. **人工/硬件项留待负责人**：
   - 真实 1000 Hz 硬件键盘轮询抖动测量（`manual`）；
   - 240 Hz 显示器上的光电传感器 + 麦克风端到端延迟测量（`manual`，仅报告不考核）。
