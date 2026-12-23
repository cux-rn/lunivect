# 2026-12-24 · T5-OPUS-P：播放队列第 3 步的引擎部分——`lnv_audio_stream_follow`（Claude）

- **分支**：`claude/T5-OPUS-P-follow`，基于第 2 步的 `3ffa9b4ed`，已合并 `origin/main`（`0b02ca72d`，到 #459）
- **状态**：`in progress`（等审查和 CI）
- **范围**：`RFC-0036` §4，和 §8 第 1、2、8 条里属于音频引擎的部分。改了 `src/audio/`、`include/lunivect/audio.h`、`tests/audio/`、`RFC-0036` §4。播放器（`src/media/`）没有动，`queue_next` 遇到重叠或不同的格式仍返回 `LNV_ERR_NOT_IMPLEMENTED`。
- 范围之外只动了一处：`LnvAudioFadeCurve` 从 `media.h` 搬到 `audio.h`。`media.h` 包含 `audio.h`，值没有变，用它的代码不用改。

## 应用能做什么了

`lnv_audio_stream_follow(output, next, prev, desc)`：`next` 从 `prev` 放到第几帧、或放完最后一个声音的那个输出帧开始，落在回调块的中间也一样。两条流的采样率、声道数可以不同。可以重叠最多 30 秒，等功率或线性曲线。可以排成链。

## 做法

- **不存倒计时**。每条流记着重采样器上次清空时环的位置，和那之后给出了多少设备帧；每块据此重算“`next` 在这一块的第几帧开始”。欠载、暂停、变速、换设备之后自然对得上，不会越走越偏。
- **先 `prev` 后 `next`**。混音里渲染一条流的代码抽成一个函数，可以只渲染块的一部分。在等的流排在它等的那条之后，所以比一块还短的流也能在同一块里接上下一条。排序每块一次，每条流只找一次它等的那条。
- **位置沿着链往后传**。还没轮到的流也告诉后一条“你从哪一帧开始”，所以后一条的 DSP 存得比中间那条还长时，也来得及提前喂。
- **提前喂**。`next` 上有限幅或 Stretch 时，提前它们存着的那么多帧开始喂，那一段输出不出声，状态仍是 `PAUSED`。提前多少、离某一帧还有多远，用同一个算式，所以同一块里两个数不会前后颠倒（有断言）。
- **曲线**。第 k 帧取 `(k + 0.5) / N`，两边加起来（线性）或平方和（等功率）正好是 1。每块开头按位置算一次正弦余弦，块内用旋转递推。位置按纳秒存，换设备采样率后长度不变。
- **命令**走原来的队列。属主记着谁在等谁，实时线程开始或取消时写回一个计数，所以“绕成环”“已经有一条在等”当场就能返回错误。

## 顺带改掉的

- 回调原来先读图、再取命令。属主在这两步之间建流并发命令，命令找不到流就丢了，`play` 也一样。现在先看队列里有几条，再读图，只处理这几条。没有测试：窗口只有几纳秒，做不出稳定的复现。
- `KI-2016`：重采样的流 `stop` 或 `seek_reset` 之后，第一个声道以外的声道漏出几毫秒旧内容。改在我们的包装里，`third_party/` 没有动。播放器定位也走这里。
- 很小的块里第一次重采样，读进的输入不够，会少给一帧（192 kHz → 48 kHz、这一块只剩 1 帧时）。现在第一次把滤波器要的一起读进来。

除了这三处，没有用 `follow` 的程序输出与以前逐位相同：用同一份随机脚本（60 个种子，4 条流，6 种采样率，限幅和 Stretch）对照过改动前后的声音、位置和状态。

## 规格没写、这次定下的

都写进了 `RFC-0036` §4 和头文件注释。

1. `prev_frame` 对应的输出帧不是整数时，取第一个不早于它的。
2. 结尾比 `prev_frame` 早到（文件头写长了）就从结尾接；`prev` 已经 `ENDED` 就马上开始。
3. `next` 从第一帧起就是目标音量，没有 5 ms 淡入；没有重叠时 `prev` 也没有收尾的 5 ms。
4. 接过去之后 `prev` 一直是 `ENDED`，`play` 不起作用，直到 `seek_reset` 或 `stop`。再用它：`stop` → 写 → `follow`；先 `seek_reset` 会马上变成 `PLAYING`，新内容可能提前响。
5. `next` 定位不取消，停止或销毁取消。
6. 等待期间暂停过的 `next`，到了时候不出声，`play` 之后从头放。应用可以随时把两条流一起暂停、一起继续，不用管走到了哪里。
7. 一条流后面只能有一条在等（`BUSY`），不能绕成环（`PRECONDITION`），再调用一次代替前一次。
8. `prev` 已经读过 `prev_frame` 返回 `PRECONDITION`。检查之后、命令生效之前刚好读过，`next` 在下一块开始，最多晚约一块。
9. 帧数从上次 `seek_reset` **或 `stop`** 算起。
10. 增加 `lnv_audio_stream_follow_desc_default()`；接口标为 `@stability experimental`。
11. `next` 已经 `ENDED`（自己放完或被接替）而没有重置，返回 `PRECONDITION`，什么都不改。实时线程写明是在第几次重置之后结束的，属主拿自己发过的重置次数比，所以刚发的 `stop` 算数。检查之后、命令生效之前刚好结束，实时线程不执行这次衔接，它保持 `ENDED`。

## 测试

`tests/audio/test_audio_follow.c`，32 个，全部用离线输出逐样本比较。对应 `RFC-0036` §8：

| §8 | 测试 |
|---|---|
| 1 无缝 | `seam_every_frame`、`other_formats`（七种组合，含 44.1→48、48→96、单声道→立体声、192→48）、`chain`、`all_streams`（64 条倒着排）、`back_and_forth`；块 64、441、1024，接缝在块的开头、中间、末尾 |
| 2 重叠 | `loudness`（不相关噪声的功率、同一段信号的电平）、`curves`、`overlap_past_the_end`、`seek_in_the_overlap` |
| 8 实时 | `while_rendering`（另一个线程不停地渲染，属主不停地发各种命令、建流、销毁）；`lnv_audio_rt_probe` 增加 1000 次回调、137 个接缝，0 次分配 |
| 取消和错误 | `called_off`、`called_off_and_played`、`too_late`、`passed_on_the_way`、`ended_needs_a_reset`、`ended_on_the_way`、`order_that_is_refused`（绕过检查发出环和重复的命令）、`errors`（含 `BITPERFECT`、队列满） |
| 其他 | `pause_both`、`prev_stays_ended`、`without_data`、`dry_before_the_frame`、`dry_in_the_overlap`、`limiter`、`stretch`、`stretch_without_content`、`chain_with_stretch`、`device_change`、`lost_device` |
| 随机 | `random`：5 条流随机操作，拿逐帧的模型对照每个样本和状态；仓库里跑 60 个种子，另外跑过 4000 个（后来又加上“接在下一帧”，包括第 0 帧，和更多的空流） |
| 随机的链 | `chain_with_limiters`：3–6 条流，长度 0 起，重叠、第 0 帧、不同采样率，限幅存 1–10 ms；带限幅和不带限幅逐样本相同，只晚第一条存的那么多；150 个种子 |
| 随机，带 DSP | `random_dsps`：限幅、Stretch、旁路、改倍速、不同的采样率，查越界、断言和音量，最后还能正常接完一串；仓库里跑 5 个种子，另外在 ASan 下跑过 200 个 |

随机操作的模型查出了五处普通用例没有想到的错，都已改好，每处补了定向用例。

通读时又查出一处**越界写**，已改好：三条流依次接，中间那条带 Stretch 或限幅，自己又没有声音可放（空的，或后一条就接在它的第 0 帧），而第一条在中间那条已经开始提前喂的时候断了数据。这时算出的“结束”比“开始”早，淡入的帧数下溢，曲线一直乘到缓冲之外。`stretch_without_content` 和 `random_dsps` 在 ASan 下都能复现。

独立审查（PR #460）查出：中间那条比后一条 DSP 存的声音短时，后一条最多晚 5660 帧（必须改）；倒着排的流排序是三次方；结束的流不重置就再用，会接着响旧内容；`KI-2016`。都已改好，先写了会失败的用例。

| 测试组 | Windows（MSVC Debug） | Linux ASan+UBSan | Linux TSan |
|---|---|---|---|
| `audio.follow.` | 32 | 32 | 32 |
| 其余音频组（不含打开真实声卡的 `audio.core.real_backend_smoke`） | 42 | 42 | 42 |
| `media.player.` | 165 | 165 | 165 |
| `media.feeder.` | 15 | 15 | 15 |
| `lnv_audio_rt_probe` | 通过 | 通过 | 通过 |

失败都是 0。`ctest` 里分成 `audio.follow` 和 `audio.follow_random` 两项，每项上限 120 秒；ASan 下本机分别是 13 秒和 18 秒。`lnv_all_cpp_unity`、`lnv_amal_full`、`lnv_amal_full_cpp`、`lnv_header_cpp` 编译通过，`AUDIO=ON`、`MEDIA=OFF` 的 Release 编译通过。改过的 `.c` 用 gcc `-O2` 的严格警告和 NDK r30 的 clang（`arm64-v8a`，`-Wconversion -Werror` 等，按 C 和 C++）检查通过。

写完后故意改坏 38 处，测试全部发现（“绕成环”那一处是靠测试卡死发现的；“提前喂的声音没有静音”一处起初没有发现，补了检查）。

## 代价

- **体积**：`lunivect.dll`（MSVC Release，只有音频模块）2 122 752 → 2 126 848 字节，代码多约 4.4 KB，超过 RFC §5 说的 3 KB。大头是渲染一条流的函数（多约 2.4 KB：算接缝、只渲染块的一部分、提前喂、两条曲线），其次是接口和检查 0.7 KB、曲线 0.6 KB，其余是命令和取消。共用收尾、每条命令只查一次流等整理省下约 0.7 KB。
- **耗时**：不用它的程序，每条流每次回调多约 5 纳秒（8 条流、64 帧的块：935 → 974 纳秒，5 次里取最小）；441 帧的块和重采样的流，差别在波动范围内。`bench-audio-dsp` 5 次的平均占用是 1.64–1.97% → 1.72–1.95%。

## 用的时候会看到的

- 两种情况下接缝不准，登记为 `KI-2005`：限幅或 Stretch 还存着接缝前后的声音时 `prev` 断了数据；两条流在延迟不同的总线上。
- 重采样的流，位置比听到的落后约 1.8 ms（44.1 kHz），以前就有，登记为 `KI-2004`。
- 每个输出多占约 4 KB（命令加了一个字段）。

## 没有测的

- 真实声卡。
- macOS、Android、iOS（只用 NDK 的 clang 做过语法检查）。
- 实测的听感：交叉淡化只按功率和电平核对。
