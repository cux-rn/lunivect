# 2026-12-23 — T5-OPUS-A：媒体播放器的播放、结束、循环和定位

- **分支**：`claude/T5-OPUS-A-player`（基于 main `efc7e681b`，还没有 PR）
- **状态**：`in progress`（等待非作者审查和 CI）
- **范围**：`src/media/media_player.c`、`include/lunivect/media.h` 的注释、`docs/rfc/0019` §5.3、`tests/media/`。解码器、`audio_feeder.c`、`audio_engine.c`、`audio_mixer.c` 由另一个分支修改，这里没有动。
- 公共函数、结构体和枚举值都没有变。播放器的行为约定在 RFC-0019 §5.3，不在 RFC-0013，所以补充写在 RFC-0019。
- `TASKS.md` 里的 `T5-OPUS-A` 是叠加窗口任务，本分支沿用了派发时给的编号，两者无关。

## 听众会遇到的问题（main 上都有失败的测试）

1. 一首歌拖动过进度、停止过或重播过之后，放到结尾不会报告结束，播放列表停住不动。没有画面的应用不调用 `acquire_frame()`，从来收不到结束事件。
2. 蓝牙这类延迟大的设备上，结束事件比最后的声音早约 0.2 秒，进度条在结尾前跳一下。
3. 放完后拖动进度，界面显示暂停，声音却响了。
4. 单曲循环只对有视频轨的文件有效；普通歌曲放一遍后没有声音，进度一直往上走。
5. 视频循环时，每轮最后 3 帧没有显示。
6. 往结尾之后跳，在用系统解码器的格式上会让播放器进入错误状态，之后再也放不了。
7. 解码出错后，同一个错误每秒报告约一百次。
8. 192 kHz 文件，或 96 kHz 文件用两倍速，声音每秒断约 20 次。
9. 速率调到 0.5 以下或 2 以上再调回来，进度倒退到静音前的位置；如果是先调速率再播放，调回后一直没有声音。
10. 音频轨关掉再打开后没有声音，进度停在 0。换轨还会取消读取器，网络流之后可能读不出数据。
11. 网络流按停止会变成错误状态。
12. 播放中再按一次播放，进度会跳。`stop()` 和循环也会发“定位完成”事件，应用会当成用户的定位。

## 状态表

播放器状态不变（`READY`、`PLAYING`、`PAUSED`、`ENDED` 等）。新增一个内部的音频阶段，三个值：

| 阶段 | 含义 | 谁当时钟 |
|---|---|---|
| `FEEDING` | 工作线程正在解码并写入音频流 | 音频流 |
| `DRAINING` | 解码器到头，音频流和设备里还有声音 | 音频流；流空了以后按同样速度走完设备延迟 |
| `DONE` | 最后一个样本已离开扬声器，或没有音频轨 | 单调时钟 |

速率超出 `[0.5, 2]` 时音频流暂停，三个阶段都用单调时钟，解码跟着时钟走并丢弃输出。

| 事件 | 音频阶段 | 播放器状态 |
|---|---|---|
| 打开文件，或换到一条音频轨 | → `FEEDING`（没有音频轨则 `DONE`） | 打开后 `READY`；换轨不变 |
| 解码器到头 | `FEEDING` → `DRAINING`；定位后什么都没写入则 → `DONE` | 不变 |
| 解码器到头，`LOOP` 且没有视频轨 | 仍是 `FEEDING`，解码器回到 0，接着写 | 不变；听到新一轮时 `generation` 加 1 |
| 流已空，设备延迟已过 | `DRAINING` → `DONE` | 不变 |
| 音频 `DONE`，视频已取完且最后一帧时长已过 | 不变 | `PLAYING` → `ENDED`；`LOOP` 时改为定位到 0，仍 `PLAYING` |
| 定位完成 | → `FEEDING`；目标在音频轨末尾或之后则 → `DONE`，不调用解码器 | 不变 |
| `seek()` | 等工作线程执行 | `ENDED` → `PAUSED`，其余不变；`ERROR` 拒绝 |
| `play()` | 不变 | → `PLAYING`；从 `ENDED` 开始时先定位到 0 |
| `stop()` | 等工作线程定位到 0；不能定位的源 → `DONE` | → `READY`，位置 0 |
| 任何错误 | 不再解码 | → `ERROR`，事件只发一次；`stop()` 可以离开 |

三条规则代替了原来分散的判断：

- 时钟只在 `PLAYING`、没有待执行的定位、没有待执行的流重置时走，否则停在锚点。定位期间锚点就是目标。
- 音频流只由一个函数启动和暂停：播放器在 `PLAYING` 且声音当时钟时它运行，其余时候暂停。
- `position()`、`poll_event()`、`acquire_frame()` 都会推进结束判断，应用定期调用其中一个就够了。

## 测试

新文件 `tests/media/test_media_player_transport.c`，22 个测试，名字以 `media.player.` 开头。全部用离线音频输出和内存里生成的 WAV，不发声、不开窗口。每个测试都在未修改的播放器上运行过，22 个全部失败，例如：

```
ended_reaches_a_player_without_video   g.ev[LNV_MEDIA_EVENT_ENDED] == 1 (0 vs 1)
decode_error_is_reported_once          g.ev[LNV_MEDIA_EVENT_ERROR] == 1 (137 vs 1)
track_change_does_not_cancel_the_reader  g.mem.cancels == 0u (2 vs 0)
video_loop_shows_every_frame           shown == 30u (27 vs 30)
```

声音是否接得上按样本检查：WAV 的每个样本里存着自己的帧号，循环测试在 200 ms 设备延迟下核对每一帧。

本机结果：

| 环境 | 媒体测试 | 音频测试 |
|---|---|---|
| Windows MSVC Debug（Vulkan 用硬件设备） | 72 个，0 失败 | 33 个，0 失败 |
| Linux clang，ASan 和 UBSan（Vulkan 只用 lavapipe） | 69 个，0 失败 | 33 个，0 失败 |
| Linux clang，TSan，只跑 `media.player.` | 33 个，0 失败 | 没有跑 |
| Linux gcc，关闭音频模块 | 44 个，0 失败 | 不适用 |

Linux 本机装了多个 Vulkan 驱动时，三个会打开 Vulkan 设备的媒体测试报 112 字节泄漏，分配来自已卸载的驱动；只留 lavapipe 就没有。

`app.player_demo` 在 Windows 上 7 个测试过了 6 个；`golden.vulkan` 需要软件 Vulkan 驱动，本机没有，创建设备就失败。`check_repo.py` 和 `check_abi.py --check` 通过。

审查报告的探针在新代码上重放：192 kHz 一倍速和两倍速、96 kHz 两倍速各 3 秒，断流次数都是 0；200 ms 设备延迟下，`ENDED` 在 1.203 秒，最后的声音在 1.200 秒离开扬声器。

## 没有测试的

- `implemented (untested on macOS、iOS、Android)`。
- 没有用真实声卡或蓝牙设备试听；设备延迟是离线输出模拟的。
- 真实的网络读取器没有测，用的是不能定位的内存读取器。
- 第 6 条用包装解码器模拟定位失败，没有用真实的 Media Foundation 文件跑。

## 留给后面的

- 暂停再恢复时进度向前跳一个设备延迟（审查报告第 7 条）：根源在 `lnv_audio_stream_position`。音频引擎改好以后，播放器在 `PAUSED` 时也应跟着音频流走到最后一个听到的样本，否则恢复时仍会跳。现在改没法测试。
- WAV、FLAC、MP3 的解码库把读取错误当成正常结尾，播放器收不到错误，会按放完处理。
- 工作线程每 10 ms 补一次缓冲。输出用低延迟模式时缓冲只有 40 ms，解码慢的文件仍可能断音，没有测。
