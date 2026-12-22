# 交接：供流器、音频引擎与解码器的播放错误

- **日期**：2026-12-23
- **分支**：`claude/T5-OPUS-A-decoders`（已合入 `origin/main` `8b0d41df0`）
- **状态**：`implemented (untested on macOS, iOS, Android)`；CI 还没有运行
- **编号**：提交前缀 `T5-OPUS-A` 与 `TASKS.md` 里的“叠加窗口”相同，两者无关。没有改动 `TASKS.md`。

每一条是一个提交，提交信息里有测试在改动前的失败输出。

## 听的人会遇到什么，改了什么

**连续播放（`src/media/audio_feeder.c`）**
- 一首歌快放完时加入下一首，应用得到“成功”，但下一首不播放。现在曲末标记推迟到环里只剩 20 ms 加两个设备周期时才写入，在那之前加入的曲目都能无缝接上；之后 `lnv_media_audio_feeder_queue_next` 返回 `LNV_ERR_PRECONDITION`，解码器仍归调用者。
- 在一首歌的最后 200～340 ms 拖动进度，动的是下一首。现在定位作用于正在听到的曲目，后面的曲目从头接上。
- 拖动进度之后，报告的接歌时间不对。现在 `boundary_ns` 按内容时间计算。原有测试的断言与 RFC-0013 矛盾，已改（16000000 → 21333333）。
- 顺带修好：一次失败的定位之后，这个流永远不会报告播完。

**暂停、恢复、拖动和曲末（`src/audio/audio_engine.c`、`audio_mixer.c`）**
- 暂停时进度和歌词向前跳（蓝牙耳机约 0.2 秒），变速时还会倒退。现在位置始终跟着听到的声音。
- 变速播放时，最后 140～300 ms 被切掉；有重采样时切掉 2 ms，有限幅器时切掉 5 ms。现在先把这些声音放完，再报告播完。
- 暂停、恢复、停止和拖动时有“哒”声。现在有 5 ms 的淡出和淡入，`BITPERFECT` 不受影响。从头播放的曲目不淡入。拖动后仍然不播放旧位置的声音。

**文件格式（`src/media/`）**
- 大于 64 KiB 的 Opus 文件没有时长，不能拖动。已修好。Vorbis 没有这个问题，只加了防回退测试。
- 由几段拼成的 Opus 文件只放第一段。现在全部播放；声道数不同的段返回 `LNV_ERR_INVALID_DATA`。
- Windows 上拖动 M4A 后，声音比进度早 3～82 ms。现在精确到帧。
- 在 M4A 末尾附近快进会报错，之后不能再播放。现在直接到曲末。
- 编辑列表损坏的 M4A 没有声音，删掉开头的 M4A 又从被删的部分放起。现在起点必须在曲目长度以内，并按时间刻度换算成帧。
- 96 kHz 等高采样率的 M4A 有时识别成错误的采样率。现在从时间刻度恢复。
- 拖动长 MP3 要等，时间与位置成正比。现在第一次拖动时建立定位表（每秒一个点，最多 16384 个），以后每次最多解码约一秒。第一次仍要通读一遍文件；读取器来自网络时，这一次会读完整个文件两遍。
- 带 LAME 标记的 MP3 拖动后，进度多出 25 ms。做上一条时发现，已修好。
- 封面大于 64 KiB 的网络音频流打不开。现在跳过这个标签；标题和封面读不到，元数据里有 `LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP`。
- 波形图在一次内存不足之后每格错开一个样本。现在失败的 `push` 不取走任何数据，可以原样再推。

文档：`RFC-0012` 写入暂停与曲末的位置规则、曲尾收尾、5 ms 淡变；`RFC-0013` 与 `media.h` 写入 `queue_next` 的返回值和定位的对象。

## 测试

每一条都先看到测试在原代码上失败。测试不出声、不开窗口，用离线音频后端和生成的文件。

- 供流器：`media.feeder.queue_next_near_end`、`…_threaded`、`error_ends_stream`、`boundary_after_seek`、`seek_applies_to_heard_track`
- 引擎：`audio.clock.position_over_pause_and_end`、`resampled_end_is_heard`、`no_clicks_on_pause_resume_seek`、`no_clicks_after_seek_with_dsps`，`audio.dsp.end_of_track_is_heard`
- 解码：`media.decode.long_ogg_duration`、`long_ogg_vorbis_duration_smoke`、`chained_opus_plays_every_link`、`m4a_seek_is_exact`、`m4a_seek_past_end`、`m4a_edit_list_range`、`m4a_high_sample_rate`、`mp3_seek_reads_little`、`unseekable_with_large_id3v2`
- 波形：`audio.analysis.waveform_after_out_of_memory`

改了三处原有断言：`test_media.c` 的接歌边界（与 RFC-0013 矛盾），`audio.clock.seek_gapless_and_eos` 和 `media.player.qa_threaded_seek_resets_audio`（定位后的 5 ms 现在是淡变；“不播放旧声音”仍然检查）。

| 环境 | 结果 |
|---|---|
| Windows，MSVC | `lnv_audio_tests` 39 项通过；`lnv_media_tests` 64 项中 63 项通过，见下面的 `media.golden.vulkan` |
| WSL Ubuntu 24.04，clang ASan + UBSan | `lnv_audio_tests` 39 项、`lnv_media_tests` 61 项通过，`lnv_audio_rt_probe` 通过（音频线程 0 次分配）；M4A 的测试在这里跳过，因为没有系统解码器 |
| WSL Ubuntu 24.04，clang TSan | `media.feeder` 7 项、`media.player` 11 项、`lnv_audio_tests` 39 项通过 |
| 模糊测试，每个 60 秒 | `media_ogg_opus`、`media_ogg_vorbis`、`media_meta_mp4`、`media_video_container`、`media_mp3`、`media_meta_id3`、`media_wav` 无发现 |

MP3 和 Opus 的模糊测试目标原来不定位，现在会向前、向后和越过结尾定位。

## 没有测试

- 未在 macOS、iOS、Android 上测试。M4A“快进超过结尾”的 macOS 部分只写了代码；在 macOS 上拖动 M4A 是否精确，没有检查。
- HE-AAC（采样率翻倍的 AAC）没有用真实文件测试。
- 没有在真实声卡和蓝牙耳机上听过，全部用离线后端和模拟延迟。
- 长 MP3 的定位只断言读取的字节数，没有重新测量时间。
- `media.golden.vulkan` 在本机 Windows 上失败，原因是没有软件 Vulkan 驱动；在 WSL 里通过。

## 留下的事

- `src/media/media_player.c:1486`（另一项任务正在改这个文件）：判断能否定位时应看 `track.is_seekable`，不是读取器的标志；拼接的 Opus 文件不能定位。
- `KI-310`：WAV、FLAC、MP3 的读取错误被当成正常播完。
- `TD-033`：播放中改限幅器的前瞻时间会“哒”一声。
- 使用 `LNV_MEDIA_FEEDER_MANUAL` 的应用必须一直调用 `pump`，直到 `reached_eof`；曲末标记现在写得更晚。
