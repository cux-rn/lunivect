# 2026-12-22 — `TD-030` 提高 `lnv-media-feeder` 线程优先级

- **分支**：`neon/TD-030-feeder-priority`（基于 `origin/main` `37a3fada7`，含 PR `#411`）
- **状态**：`in progress`（待 CI 与审查）

## 改动摘要

- `src/media/audio_feeder.c`：在 `feeder_thread_main_` 入口直接复用既有公共函数（无新增平台头文件、无公共 API / ABI 变更，失败静默忽略）：
  ```c
  (void)lnv_thread_set_current_priority(LNV_THREAD_PRIORITY_HIGH);   /* best effort (TD-030) */
  ```
  - Windows：`THREAD_PRIORITY_ABOVE_NORMAL`（较默认 `+1`）
  - macOS：`QOS_CLASS_USER_INITIATED`
  - Linux：`nice -4` / Android：`nice -5`（受 `RLIMIT_NICE` 约束时静默回退）
- 注：喂料线程同时负责解码；提高优先级后极慢的解码器会占用更多 CPU，常见格式解码耗时很短，可接受。
- `TECH_DEBT.md`：标注 `TD-030` 已有本 PR 修复（待合入后关闭）。

## 60 秒 CPU 满载静音 `LOW_LATENCY` 前后实测对比

Windows 11 Release，WASAPI 48 kHz 2ch，S16 内存静音 WAV，`ring_cap = 2048` 帧（`42.67 ms`），`SDL_HINT_TIMER_RESOLUTION=0`（默认空闲计时器）：

| 场景 | `burn` 线程数（逻辑核 24） | `min_buffered` | `underruns` | `frames_played` / `frames_pushed` | 主线程 `samples` |
| :--- | ---: | ---: | ---: | ---: | ---: |
| 修改前（`origin/main` `37a3fada7`） | 24（1× 核） | `128`（2.67 ms） | `0` | `2879520` / `2881568` | `3452` |
| 修改前（`origin/main` `37a3fada7`） | 48（2× 核） | `0`（0.00 ms） | **`1304`** | `2372672` / `2374240` | `1138` |
| 初版（`THREAD_PRIORITY_HIGHEST`, +2） | 48（2× 核） | **`1088`（22.67 ms）** | **`0`** | `2880960` / `2883008` | `1177` |
| **当前（`LNV_THREAD_PRIORITY_HIGH`, +1）** | 48（2× 核） | **`1088`（22.67 ms）** | **`0`** | **`2880000` / `2882048`** | `3814` |

- 未在本机实测 Linux / macOS / Android 平台优先级行为（无 root 权限下 Linux `setpriority(-5)` 会静默保持默认优先级；由 CI 验证编译与回归测试）。
