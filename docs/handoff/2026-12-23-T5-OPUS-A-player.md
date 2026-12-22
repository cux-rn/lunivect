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

- WAV、FLAC、MP3 的解码库把读取错误当成正常结尾，播放器收不到错误，会按放完处理。
- 工作线程每 10 ms 补一次缓冲。输出用低延迟模式时缓冲只有 40 ms，解码慢的文件仍可能断音，没有测。

## 与解码分支合并以及独立审查之后（2026-12-23）

这个分支合进了 `claude/T5-OPUS-A-decoders`（见 `2026-12-23-T5-OPUS-A-decoders.md`），两部分一起开 PR。独立审查用探针确认了下面几处，都已改好：

| 问题 | 改法 | 测试 |
|---|---|---|
| 解码器还在找目标位置时时钟照走：进度跳回旧位置，旧声音放完还会误报 `ENDED` | 定位执行期间时钟停在目标 | `position_during_a_slow_seek` |
| 出错后换音轨或改速率，工作线程占满一个核；拖动（`SCRUB`）时也是 | 请求还不能执行时照样睡眠，按节流时间醒来 | `worker_sleeps_while_a_seek_waits` |
| 设备断开、输出自己暂停了流之后，`play()` 没有声音 | `play()` 发现流被暂停就重新启动它 | `play_after_the_device_went_away` |
| 没取走的 `ENDED` 在随后的 `seek()`、`play()`、`stop()`、`open()` 之后才被读到，播放列表会多跳一首 | 这几个调用收回还没取走的 `ENDED`；`open()` 也收回上一个源的 `ERROR` | `ended_is_not_reported_late` |
| 按画面呈现时刻查歌词，会提前进入下一轮循环 | 问未来的时刻不再改变状态 | `a_question_about_later_changes_nothing` |
| 拖动后新位置先响几毫秒、断一下、再接上（供流线程同样） | 等音频线程丢掉旧声音再写，最多等 100 ms | `sound_after_a_seek_has_no_gap`、`media.feeder.seek_into_a_full_ring` |
| MP3 第一次拖动时读取失败，程序中止 | 建定位表期间保留文件开头；读取失败就不用那张表 | `media.decode.mp3_seek_reads_little` |

44.1 kHz 的歌在 48 kHz 设备上拖到最后 1.5 ms，`ENDED` 不来：合并解码分支后已不再出现。判断里依赖位置的那个条件也删掉了，改由 `lnv_audio_stream_position` 在定位还没生效时报告 `PLAYING`。`ended_after_a_seek_to_the_last_samples` 和 `position_over_a_short_pause` 守着这两处，它们在改之前的代码上也能通过。

音频引擎现在让切断的声音在 5 ms 内淡出、从中间开始的声音淡入，七个旧测试按这个改了判断的时刻。

同时按审查的其余意见改了：

- 有视频轨、程序不取画面时也会正常结束和循环；放完后还能取到最后一帧。
- 不能定位的源只能放打开时选的音轨，可以关掉，不能换（`LNV_ERR_UNSUPPORTED`）。原来关掉再打开会跳过一段内容。
- 定位期间 `playback_rate` 是 0，`lnv_media_position_at` 不会推算过头。
- 曲末按帧数比较，离结尾不到半帧的目标也算结尾。
- 放完后丢失图形设备，恢复后仍是 `ENDED`，`play()` 从头开始。
- 音轨打不开又 `stop()` 之后，`play()` 返回 `LNV_ERR_UNSUPPORTED`，不再无声地走时间。
- 时长未知又关掉声音轨时，不会立刻报 `ENDED`。
- 结束判断去掉了多余的条件，位置一直跟着音频引擎报告的“听到哪里”。

没有改的：超过 2 倍速且视频解码跟不上时 `ENDED` 不来，main 上也有，见 KI-313。

## 第二轮独立审查之后（2026-12-23）

播放器复核有一处必须改，解码部分有七处可以以后改的；都一起改了。

| 问题 | 改法 | 测试 |
|---|---|---|
| 带视频轨的文件，应用每 250 ms 查一次进度时，1 秒的片段要 2.5 秒才报 `ENDED` | 记下上次查询时的内容时间，工作线程解出的画面不晚于它就先清空队列 | `media.player.video_with_a_slow_timer` |
| 暂停再恢复，进度向前跳一个设备延迟 | 暂停后位置跟着设备放完 | `media.player.position_over_a_long_pause` |
| `on_device_lost()` 调用两次，恢复后变成 `PAUSED` | 第二次不改状态 | `media.player.device_lost_during_a_seek` |
| MP3 建定位表时短读之后断线，程序中止 | 落在保留的文件开头里的数据都从那里取 | `media.decode.mp3_seek_reads_little` |
| 读取器每次只给一点数据：WAV 错位，MP3 没有声音，每次 1 字节时打不开 | 读到要求的长度为止 | `media.decode.reader_that_returns_little` |
| 不能定位的网络 MP3 打不开 | 不给 dr_mp3 定位回调；探测只读保留的开头 | `media.decode.unseekable_mp3` |
| 序列号相同的 Opus 首尾相接，第二段报错 | 带 `OpusHead` 的起始页开始新的一段 | `media.decode.opus_long_trim_and_same_serial` |
| 末页剪掉多于一个包的 Opus，多放最多 20 ms | 末页的所有包都按末页时间剪短 | 同上 |
| 停止后从头播放，放出还没取回的上一首 | 停止后位置是 0，所以另外记住已经听到第几首 | `media.feeder.stop_and_start_over` |
| 停止、写入、播放连着调用，开头丢失 | `STOP` 只丢弃调用之前写入的内容 | `media.feeder.stop_keeps_what_follows` |
| 16 首放完的没有取回时，下一首不播 | `queue_next` 返回 `LNV_ERR_BUSY` | `media.feeder.too_many_finished` |
| 挂着变速时，在最后 100 多毫秒暂停再恢复，剩下的没有声音 | 收尾时淡入也前进 | `audio.clock.tail_of_dsps` |

补上的测试：`the_newest_seek_wins` 拦住第二个定位；定位期间速率为 0；`position_after_an_unattended_seek`；`seek_near_the_end_after_the_end`；`open_forgets_the_old_error`；不能定位的流调速后马上 `stop()`；`media.feeder.seek_during_a_read`、`on_a_used_stream`、`seek_in_an_unseekable_track`；停止时的淡出；从收尾中往回拖之后再到曲末；建 MP3 定位表时内存不足。

留下的事：

- 剪接过的 MP3 拖动后最多差约 0.2 秒，见 KI-314。
- 变速改回 1 倍时，进度仍会向前跳约 0.16 秒：变速器里还留着这么多声音，随它一起丢掉。
- 取回放完的曲目后，在切换点之前拖动会动到下一首；已排队的下一首不能更换。两条都由 RFC-0036 的播放队列解决。

## 第三轮独立审查之后（2026-12-23）

- Windows 上播放带声音的 MP4：1 倍速会放出错误的声音，3 倍或 4 倍速约 15 秒后以 `LNV_ERR_IO` 停下。声音和画面的解码器各在自己的线程里读同一个文件，共用一个读取位置，互相把对方的位置改掉。现在解码器都按位置读（`lnv_mr_read_at_`），一次只有一个线程在读。Android、苹果和 dav1d、FFmpeg 的读取也一起改了。测试 `media.video.and_audio_at_once`，修复前每次都失败。
- 因此自定义读取器的回调不会被两个线程同时调用，这一条写进了 `LnvMediaReader` 的注释。
- 跳转时文件读不出来，以前多数报 `LNV_ERR_INVALID_DATA`（文件损坏），现在报 `LNV_ERR_IO`。
- M4A 第一次跳转前要读开头量一个时间差（KI-315）。开头读不出来时，以前每次跳转都失败；现在先不修正，下次再量。测试 `media.decode.m4a_seek_with_a_failing_read`：让每一次读取轮流失败，之后都能恢复，没有内存泄漏。
- 快进解码跟不上、只显示关键帧时，如果应用很少取画面，工作线程会反复解同一个关键帧，占满约一个半核心。测试 `media.player.key_frames_for_a_slow_owner`。
- Windows 上每次跳转会重新打开解码器，要多读几次文件。本地文件只要几毫秒；每次读取要 20 毫秒的慢速来源，4 分钟的歌第一次约 340 毫秒，以后约 150 到 170 毫秒。不重新打开的话，跳转后可能永远等不到数据（KI-315）。
- 登记了 KI-325 到 KI-328，没有修。
- 供流器只在应用调用它的函数时才知道“已经听到第几首”。听到下一首后一直没有调用，停止后再 `feeder_seek(0)`，可能放出上一首。这是读代码得出的，由 RFC-0036 的播放队列解决。
- 测试发现不了的改坏：跳转后不清 `video_seen_ns`；`take_finished` 不减 `heard`；KI-315 的旧跳转方式（本机要跳几千次才卡住，测试只跳 400 次）；不测时间差（只在 Windows Server 上有区别）。
