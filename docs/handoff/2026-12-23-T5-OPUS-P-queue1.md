# 2026-12-23 · T5-OPUS-P：播放队列第 1 步——直通输出出声、播放中换输出（Claude）

- **分支**：`claude/T5-OPUS-P-queue1`，基于 main `37de8f228`，已合入 #447、#448、#449 的分支
- **状态**：`in progress`（等待审查和 CI）
- **范围**：`RFC-0036` §9 第 1 步。改了 `src/media/media_player.c`、`include/lunivect/media.h`、`tests/media/test_media_player_transport.c`、`RFC-0019` §5.3。混音器（`src/audio/`）和解码器没有动。

## 应用能做什么了

1. **`BITPERFECT` 输出在 1 倍速出声**，音频时钟是主时钟。以前任何速率都没有声音。输出的字节和源文件相同：16、24 位，以及 8 位和 16 位放进更宽的格式。速率不是 1 时和以前一样静音并发 `AUDIO_MUTED_FOR_RATE`，改回 1 后声音回来。`set_volume` 不为 1 返回 `LNV_ERR_PRECONDITION`，`set_muted` 可用。
2. **`lnv_media_player_set_audio_output`**：任何状态下换输出，从听到的位置继续，状态、画面和 `generation` 不变。返回后旧输出可以立刻关掉，设备已经拔掉时也一样，还可以在旧输出的 `on_event` 里调用。新输出不接受格式时返回错误，旧输出上的声音不中断。
3. **`LnvMediaPlayerDesc.audio_bus`**：声音走指定的总线。同一个输出上换总线也用上面的函数。
4. **`LnvMediaPosition`、`LnvMediaPlayerEvent` 有 `item_id`**，`open` 打开的是 0。
5. **KI-328 已修**：速率改回 1 倍不再丢约 0.16 秒的声音。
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

## 没有测的

- 真实声卡，包括真的拔掉设备。测试用离线后端模拟断开。
- macOS、Android、iOS。
- 独占输出上的 FLAC（16、20、24 位）。逐字节比较用了 WAV（8、16、24 位）和 16 位 ALAC。
