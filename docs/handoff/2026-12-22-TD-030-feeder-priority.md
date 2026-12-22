# 2026-12-22 — `TD-030` 提高 `lnv-media-feeder` 线程优先级

- **分支**：`neon/TD-030-feeder-priority`（基于 `origin/main` `37a3fada7`，含 PR `#411`）
- **状态**：`in progress`（待 CI 与审查）

## 改动摘要

- `src/media/audio_feeder.c`：在 `feeder_thread_main_` 入口新增 `feeder_raise_thread_priority_()`，尽力将专用后台喂料线程 `lnv-media-feeder` 优先级小幅抬高（无公共 API / ABI 变更，失败静默忽略，绝不设为 `TIME_CRITICAL` 以免抢占系统与实时音频线程）：
  - Windows：`SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST)`（较默认 `+2`）
  - macOS：`pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0)`
  - Linux / Android：`setpriority(PRIO_PROCESS, 0, -5)`（受 `RLIMIT_NICE` 约束时静默回退）
- `TECH_DEBT.md`：标注 `TD-030` 已有本 PR 修复（待合入后关闭）。

## 60 秒 CPU 满载静音 `LOW_LATENCY` 前后实测对比

Windows 11 Release，WASAPI 48 kHz 2ch，S16 内存静音 WAV，`ring_cap = 2048` 帧（`42.67 ms`），`SDL_HINT_TIMER_RESOLUTION=0`（默认空闲计时器）：

| 场景 | `burn` 线程数（逻辑核 24） | `min_buffered` | `underruns` | `frames_played` / `frames_pushed` | 主线程 `samples` |
| :--- | ---: | ---: | ---: | ---: | ---: |
| 修改前（`origin/main` `37a3fada7`） | 24（1× 核） | `128`（2.67 ms） | `0` | `2879520` / `2881568` | `3452` |
| 修改前（`origin/main` `37a3fada7`） | 48（2× 核） | `0`（0.00 ms） | **`1304`** | `2372672` / `2374240` | `1138` |
| 修改后（`TD-030`） | 48（2× 核） | **`1088`（22.67 ms）** | **`0`** | **`2880960` / `2883008`** | `1177` |

- 未在本机实测 Linux / macOS / Android 平台优先级行为（无 root 权限下 Linux `setpriority(-5)` 会静默保持默认优先级；由 CI 验证编译与回归测试）。
