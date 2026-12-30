# 09 · 帧调度系统

> 状态：Phase 0 草案 · 2026-12-01
> 原则：**帧时间稳定性优先于平均 FPS**；静止时不渲染；所有动画按"预测呈现时间"采样，从不按帧计数推进。

## 1. 调度模式

| 模式 | 何时渲染 | 默认用于 |
|---|---|---|
| `ON_DEMAND` | 仅当有脏区（输入、属性变化、定时器、数据更新） | 桌面工具、Studio |
| `ANIMATING` | `ON_DEMAND` 的子状态：存在活动动画时按显示器节拍连续渲染，动画结束自动回到按需 | 自动 |
| `CONTINUOUS` | 每个显示周期都渲染 | 游戏、音游、可视化 |

Embedded 模式下由宿主决定何时调用；Lunivect 通过 `lnv_ui_needs_frame(ui, &next_deadline_ns)` 告诉宿主"是否需要下一帧、最迟何时"。

## 2. Standalone 主循环（单线程，Phase 1）

```
loop:
  if mode == CONTINUOUS or ui.has_active_animations:
      wait_frame_slot(window)              # 等待交换链可用（见 §3），带超时
  else:
      wait_platform_events(until = min(next_timer, next_animation_start))
  t_input = now()
  pump_events()                            # 事件保留操作系统时间戳
  t_present = predict_present_time(window) # 见 §4
  update(t_present)                        # 动画、绑定、定时器按 t_present 采样
  layout()                                 # 仅脏子树
  record()                                 # 显示列表
  submit_and_present()
  collect_frame_stats()                    # CPU 段时间、GPU 时间、呈现统计
```

**关键顺序**：先等交换链、后采样输入。这样输入与画面之间只隔一帧（"just-in-time" 采样），而不是在 Present 阻塞前就读完输入。

**实现（T1-APP-01，RFC-0003，`src/app/app.c`）**：
- `wait_frame_slot` 是 `lnv_gpu_swapchain_wait`，在 GPU 帧之外调用（D3D11 帧延迟可等待对象、Vulkan `VK_KHR_present_wait`、Metal 每张画布的 `presentedTime`）；iOS 上由屏幕叫，等不到就跳过这一次（KI-2271）；之后抽取全部平台事件，再逐个窗口渲染（每窗口一个 GPU 帧）。抽取事件只发生在帧外，因此 Windows 模态循环里的实时调整尺寸回调总能开新帧（§8）。
- 没有窗口要渲染时，`lnv_platform_wait_event(-1)` 无超时睡眠；Phase 1 没有定时器与动画系统，"动画"由帧回调返回 `true` 表示（§1 的 ANIMATING）。
- 预测呈现时间暂用 §4 的第三级来源（帧开始时刻 + 主显示器刷新周期，KI-027）；§10 的统计中 GPU 时间、实际呈现时间、draw call 数等尚未记录。

## 3. 各后端的低延迟呈现配置

| 平台/API | 配置 | 说明 |
|---|---|---|
| Windows / DXGI（D3D11/D3D12） | Flip 模型（`DXGI_SWAP_EFFECT_FLIP_DISCARD`）、`FRAME_LATENCY_WAITABLE_OBJECT` + `SetMaximumFrameLatency(1)`；`ALLOW_TEARING` 仅在用户开启"低延迟/VRR"且系统支持时 | 等待对象在 §2 的 `wait_frame_slot` 中使用；Present 使用 `SyncInterval=1`（VSync）或 `0 + ALLOW_TEARING`（VRR/无垂直同步） |
| Vulkan（Windows/Linux/Android） | `FIFO`（默认，所有实现必须支持）、`MAILBOX`（若支持，用于低延迟+无撕裂）、`IMMEDIATE`（可选）；有 `VK_KHR_present_wait`/`present_id` 时用于等待呈现完成以控制在途帧 | 无 present_wait 时用 fence 限制在途帧为 1–2 |
| macOS / iOS（Metal） | `CAMetalLayer.maximumDrawableCount = 3`，和几帧在途无关（一张显示着，一张等着显示，一张在画；只有两张时每帧都要多等一个周期），交出去还没显示的不超过两帧（否则每帧都晚一个周期，KI-2271）；以显示链接（`CADisplayLink`）驱动，使用其目标时间戳作为预测呈现时间 | 主线程驱动；ProMotion 动态刷新率需 `preferredFrameRateRange` |
| Android | `AChoreographer` 帧回调（API 33+ 可获取帧时间线与预期呈现时间）；Vulkan `FIFO`；评估 Android Frame Pacing（Swappy）库 | Surface 销毁时立即停止渲染 |

精确的 API 可用性与最低系统版本在 PoC-2/PoC-7 中逐项核验并写入平台文档，不在此处假设。

## 4. 预测呈现时间

- 定义：本帧图像预计出现在屏幕上的时刻 `t_present`（系统单调时钟）。
- 来源优先级：平台提供的目标时间戳（CADisplayLink、Choreographer 帧时间线）> 呈现统计外推（DXGI `GetFrameStatistics` 的 `SyncQPCTime` + 刷新周期）> 上一帧呈现时刻 + 刷新周期。
- 平滑：对呈现间隔做滑动中位数，抵抗个别抖动；检测刷新率变化（VRR、窗口拖到另一显示器）后重置。
- 用途：UI 动画、Game2D 插值、音游音符位置（见 `docs/multimedia/01-time-and-clocks.md`）都以 `t_present` 为采样时刻。

## 5. 丢帧策略

- 错过一个周期时**不补帧**：下一帧直接按新的 `t_present` 采样，画面跳到正确位置。
- 统计：每次实际呈现间隔 > 1.5 × 刷新周期记为一次掉帧；连续掉帧记录为卡顿事件，带当帧各阶段耗时，供 Inspect 与基准工具使用。

## 6. 240 Hz 帧预算（初步目标，待 PoC-6 校准）

周期 4.17 ms。UI 线程目标（典型 Gallery 界面，局部更新）：

| 阶段 | 目标 P99 |
|---|---|
| 事件处理 + 动画 | 0.3 ms |
| 样式 + 布局（增量） | 0.5 ms |
| 显示列表录制 | 0.6 ms |
| GPU 命令翻译 + 提交 | 0.6 ms |
| **CPU 合计** | **≤ 2.0 ms**（为驱动与系统留出约 50% 余量） |
| GPU 执行 | ≤ 2.0 ms（1440p，中端独显） |

## 7. 多窗口与多显示器

- 每个窗口独立交换链、独立预测呈现时间（各自显示器的刷新率）。
- 只渲染脏窗口。多个窗口都在动画时，每个窗口按自己的等待对象节拍渲染；单线程下按"最早截止时间优先"排序。
- 多个 VSync 交换链在同一线程上串行等待可能互相拖慢——PoC-6 测量 2 个 144/60 Hz 混合窗口的帧时间分布后，决定是否在 Phase 2 引入渲染线程。单个窗口的已经量过，1.0 不做（`RFC-0057`）；两块刷新率不同的屏幕未测。

## 8. 窗口尺寸调整

- Windows 的模态尺寸调整循环会阻塞普通消息循环：平台后端在 `WM_SIZE`/`WM_PAINT`（SDL3 中为事件监视回调）中同步执行一帧，保证拖动时内容实时重排。
- 调整期间交换链 `ResizeBuffers` 合并：同一帧内多次尺寸变化只执行最后一次。
- **实现**：SDL3 在模态循环里约每 10 ms 发一个 `data1 = 1` 的 expose，并先调用事件监视回调；Platform 的 `lnv_platform_set_live_resize_callback` 把这个时机交给 App，App 在回调里处理已收到的事件（不再抽取）并立即渲染该窗口。交换链只在渲染前调成窗口当前像素尺寸，所以多次变化自然合并。Windows 上使用 D3D11 或 D3D12 时，App 还让 Platform 在 `WM_SIZING`（窗口尚未改变尺寸）时按即将采用的尺寸调用同一个回调，使内容和边框通常在同一次合成里出现；仍然晚到的部分显示窗口底色（RFC-0003 Rev 2，KI-300）。真实拖动用 `tests/manual/win32_drag_resize.cpp` 验收。

## 9. 游戏模拟的固定步长

Game2D 使用累加器固定步长（默认 120 Hz，可配），渲染按 `t_present` 在两个模拟状态之间插值；音游判定不依赖模拟步长（见音游设计）。

## 10. 统计输出（供基准与 Inspect）

每帧记录：`frame_id, t_input, t_update_begin, t_record_end, t_submit_end, t_present_predicted, t_present_actual(若平台可得), gpu_time_ns, draw_calls, triangles, upload_bytes`。环形缓冲保留最近 10 000 帧，可导出 CSV。
