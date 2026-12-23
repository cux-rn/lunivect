# 2026-12-23 · T5-OPUS-P：播放队列第 1 步——直通输出出声、播放中换输出（Claude）

- **分支**：`claude/T5-OPUS-P-queue1`，基于 main `37de8f228`，已合入 #447、#448、#449 的分支
- **状态**：`in progress`（等待审查和 CI）
- **范围**：`RFC-0036` §9 第 1 步。改了 `src/media/media_player.c`、`include/lunivect/media.h`、`tests/media/test_media_player_transport.c`、`RFC-0019` §5.3。混音器（`src/audio/`）和解码器没有动。

## 应用能做什么了

1. **`BITPERFECT` 输出在 1 倍速出声**，音频时钟是主时钟。以前任何速率都没有声音。输出的字节和源文件相同：16、24 位，以及 8 位和 16 位放进更宽的格式。速率不是 1 时和以前一样静音并发 `AUDIO_MUTED_FOR_RATE`，改回 1 后声音回来。`set_volume` 不为 1 返回 `LNV_ERR_PRECONDITION`，`set_muted` 可用。
2. **`lnv_media_player_set_audio_output`**：任何状态下换输出，从听到的位置继续，状态、画面和 `generation` 不变。返回后旧输出可以立刻关掉，设备已经拔掉时也一样，还可以在旧输出的 `on_event` 里调用。新输出不接受格式时返回错误，旧输出上的声音不中断。
3. **`LnvMediaPlayerDesc.audio_bus`**：声音走指定的总线。同一个输出上换总线也用上面的函数。
4. **`LnvMediaPosition`、`LnvMediaPlayerEvent` 有 `item_id`**，`open` 打开的是 0。
5. **KI-328 已修**：速率改回 1 倍不再丢约 0.16 秒的声音，之后的声音是原样。
6. 顺带修正：静音的播放器打开文件时，以前会漏出 5 ms 从满音量淡出的声音。

## 换输出的做法

- 先在新输出上建流。建不成就返回，什么都没有变。
- 工作线程只在播放器的锁里使用音频流，解码在锁外。换的时候在锁里一次换掉输出、总线和流，之后没有别人知道旧流，再在锁外销毁它。读文件卡住时换输出也不用等。
- 时钟停在听到的位置。工作线程把解码器放回那里，再让新流从那里开始（`audio_restart`）。只动声音，不走定位，所以不发 `SEEK_COMPLETED`，画面不重新解码。
- 从混音输出换到 `BITPERFECT`，或打开时没有输出、后来才给，要重开音频解码器，会等正在进行的一次读取。其他情况立刻返回。

## 规格没写或与现实不符的地方

1. **音量不是 1 时换到 `BITPERFECT`**：返回 `LNV_ERR_PRECONDITION`，不改音量。直接收下会让十分之一的音量突然变成满音量。
2. **`RFC-0036` §3.7 与 §3.6 冲突**：§3.7 说应用在 `ENDED` 之后按新格式重开输出，再用 `set_audio_output` 换上。这时旧文件还开着，新输出不接受它的格式，按 §3.6 要返回错误。应用要先 `lnv_media_player_close`，没有打开文件时什么输出都收；已写进头文件注释，RFC 的这一句已修订。
3. **不能定位的源**：解码器回不到听到的位置，换输出会丢掉缓冲里的声音（最多约 0.34 秒）。需要重开解码器的两种情况返回 `LNV_ERR_UNSUPPORTED`。
4. **内存不足，工作线程没能重新启动**：播放器进入 `ERROR`，要关掉再打开。换音轨时也是这样。

## 新登记

- KI-356：`LOW_LATENCY` 输出上速率不是 1 时仍按 1 倍速播放，没有任何提示。以前就有，没有修。

## 测试

`tests/media/test_media_player_transport.c` 新增 33 个测试，全部用离线输出和自带帧号的生成文件，不开声卡，不开窗口。先在旧的播放器上跑过最初的 30 个，28 个失败。

本机结果（全部通过）：

| | Windows（MSVC Debug） | Linux ASan+UBSan | Linux TSan | Linux GCC Release |
|---|---|---|---|---|
| `media.player.` | 94 | 94 | 94 | 94 |
| `media.feeder.` | 15 | 15 | 15 | 15 |
| `media.decode.` | 27 | 27 | 27 | 27 |
| `media.video.` | 23 | 20 | 20 | 20 |
| 音频离线组（不含会打开真实声卡的 `audio.core.real_backend_smoke`） | 39 | 39 | 39 | 39 |

- Linux 上 `output_change_of_a_film` 和 `output_change_to_bitperfect_with_alac` 跳过，那台系统没有 AAC、ALAC 解码器。换输出时画面不中断、系统解码器换到独占输出，只在 Windows 上测过。
- `lnv_all_cpp_unity`、`lnv_amal_full`、关掉音频的 Linux 构建都通过；`check_repo.py`、`check_abi.py --check`、`known_issues.py check` 通过。

逐条故意改坏 37 处。第一轮有 7 处没有被发现：4 处是测试漏了，已补，再改坏都能发现；2 处是代码多余，已去掉；剩下 1 处没有测试能发现：换输出之前解出的那一块如果照样写进新流，接着的 `seek_reset` 也会丢掉它，听不出区别。

## 通读之后又改的三处

和 `#447`（HE-AAC）合到一起时发现，都先写了会失败的测试：

1. **解码器给出的声道比文件头多时写越界**。单声道 HE-AAC 在 Windows 上输出两个声道，缓冲区按文件头的声道数分配。现在按解码器的格式分配。测试 `media.player.format_of_the_decoder`，改之前崩溃。
2. **打开时没有输出、后来才给**：新流用的是按文件头推算的格式。文件头写一半采样率的 HE-AAC 会放错速度。现在打开解码器后格式不同就重建流。同一个测试。
3. **换到 `BITPERFECT` 时第二个解码器没有打开成功**：它读文件头时挪动了共用的读取位置，旧的解码器接着从错误的地方读。现在失败后把读取位置放回去。测试 `media.player.output_change_with_a_read_error`，改之前会跳回开头附近重放。

合并后的结果：Windows 上 `media.player.` 97、`media.decode.` 30、`media.feeder.` 15、`media.video.` 24、`media.meta` 7，全部通过。上面的表是合并之前的。

## 独立审查之后

审查者看的是 `abc6005e5`，提了 3 处必须改和几条建议，都改了，每处都先有会失败的测试：

| 问题 | 改法 | 测试（`media.player.`） |
|---|---|---|
| 换输出途中网络断开，读取器放不回去：旧的声音从文件开头接着放，也不报错 | 放不回去时让工作线程把旧解码器重新定位到听到的位置 | `output_change_when_the_reader_breaks` |
| 系统解码器自己的线程还在读文件时，属主线程不加锁地移动读取位置 | 拿 `at_mutex` | `output_change_while_somebody_reads` |
| 文件头写的声道数或采样率不对时，合适的 `BITPERFECT` 输出被拒绝 | 按解码器的格式建流；打开时没有输出的文件先开解码器再建流 | `output_change_with_a_wrong_header` |
| 没有声音的速率下换输出，位置会倒退 | 没有声音时，等待重置的期间时钟照走 | `output_change_at_a_silent_rate_unwatched` |
| 速率回到 1 倍后变速器一直留着，声音不是原样，多占一个核的 1.8% | 把声音放回听到的位置，重置时取下变速器 | `back_at_1x_the_samples_are_the_tracks` |
| 换输出让声音回来时，画面重新定位 | 声音自己会放到正确的位置，不再定位 | `output_change_to_bitperfect_and_back` |
| （复核时发现，由上一行带进来）工作线程还在放置解码器时声音回来，位置倒退，走过的内容再放一遍；定位慢的源上才听得出 | 放完后锚点变过就从新的位置再放一次 | `sound_comes_back_during_a_restart` |

另外补了审查者改坏后没被发现的几处的测试。审查者还测过：FLAC 16、24 位在直通输出上逐字节相同；AV1 加 ALAC 的影片反复换到直通输出，250 帧各显示一次。

新登记 `KI-389`（ffmpeg 写的 `.mp4` 里的 ALAC 在 Windows 上打不开），和这个 PR 无关。

故意改坏这次改的 12 处，9 处有测试发现。没发现的 3 处：重新放置声音之前多查一次有没有定位在等（去掉只会多做一次定位）；打开第二个解码器后核对采样率、声道（现在流本来就按解码器的格式建，这两项是保险，没有办法让它们不同）。

结果（合并了 main `199d69dfa` 之后）：

| | Windows（MSVC Debug） | Linux ASan+UBSan | Linux TSan |
|---|---|---|---|
| `media.player.` | 104 | 104 | 104 |
| `media.decode.` | 31 | 31 | 31 |
| `media.feeder.` | 15 | 15 | 15 |
| `media.video.` | 24 | 没有跑 | 没有跑 |
| `media.meta` | 7 | 7 | 7 |

全部通过。Linux 上跳过的除上面两个以外，还有 `output_change_with_a_wrong_header`、`format_of_the_decoder`（没有 AAC、ALAC 解码器）。

顺带修了 `#449` 的一个错：`media.decode.unseekable_mp3` 里的读取器没有清零，新加的字段是随机值，测试时好时坏。

**已知的代价**（复核时实测，没有改）：速率回到 1 倍时要重新定位一次，声音短暂停住。滑块从 1.2 拖到 0.8 共静音约 170 ms，每次定位要 300 ms 的源上约 475 ms；在 1 倍附近不停来回拖时大半没有声音，停手后恢复。以后觉得碍事，可以等速率在 1 倍停一小会儿再重新放置。

## 没有测的

- 真实声卡，包括真的拔掉设备。测试用离线后端模拟断开。
- macOS、Android、iOS。
- 独占输出上的 FLAC 没有放进仓库的测试（审查者用 16、24 位的文件测过）；20 位没有测。
