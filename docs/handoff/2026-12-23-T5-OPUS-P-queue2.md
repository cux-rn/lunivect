# 2026-12-23 · T5-OPUS-P：播放队列第 2 步——同一条流上的下一首、片段、逐曲增益、A–B 循环（Claude）

- **分支**：`claude/T5-OPUS-P-queue2`，基于第 1 步的 `ccb93bb55`（PR #450），已合并 `origin/main`（`95299964d`）
- **状态**：`in progress`（独立审查查出的问题已改，等 CI）
- **范围**：`RFC-0036` §9 第 2 步。改了 `src/media/media_player.c`、`include/lunivect/media.h`、`tests/media/test_media_player_transport.c`、`RFC-0036`。混音器（`src/audio/`）和解码器没有动。

## 应用能做什么了

1. **`lnv_media_player_queue_next` / `_clear_next`**：排一首下一首，逐样本无缝，变速时也不断。事件 `ITEM_STARTED`、`ITEM_RELEASED`、`ITEM_FAILED`。
2. **`lnv_media_player_open_item`**：只放文件的一段，`position`、`duration_ns`、`seek` 都从这一段的开头算起。CUE 的 1/75 秒正好是 588 帧，相邻的曲目用同一个解码器，不重新定位。
3. **逐曲增益**：正好在接缝处切换。
4. **`lnv_media_player_set_loop_range`**：A–B 循环，只有声音时逐样本无缝；有画面时靠定位回到 A 点。

还没有的（第 3 步）：重叠、不同的采样率或声道数，返回 `LNV_ERR_NOT_IMPLEMENTED`，已登记到 `docs/status/feature-matrix.md`。

## 做法

- **一条时间线**。音频流从上次重置起写了多少帧就是时间线的长度，引擎报的位置就是听到了哪里。时间线上的声音分成几段（`parts`），每段记着从哪里开始、对应项目的什么时间、是不是新的一首、是不是一轮一轮重复。属主看时钟时，听到的位置过了下一段的开头才换过去，`ITEM_STARTED`、`position`、`duration_ns` 都在这时切换。没有声音时，同一条时间线由单调时钟推动。
- **接缝**。工作线程解码到末尾（解码器给不出数据，或到了片段的结束帧、B 点）时决定后面接什么，顺序是：A–B 范围、下一首、整曲循环、结束。先在锁里记账，需要定位时再到锁外做，回来后重新核对，属主在这期间改了主意，解出来的那一块就不用。
- **下一首由单独的线程打开**（`media-next`），做完就退出。打开、定位和第一次读取都可能卡在网络上，在工作线程上做会让当前项目断声。它预读一块（2048 帧），所以打不开、读不了的文件马上就能报告。
- **交还源**。放完、取消、打不开的项目都由工作线程收拾：等准备线程退出、销毁解码器、解除占用，再发 `ITEM_RELEASED`。工作线程就是最后一个读源的人，所以发出之后不会再有人碰它。没有工作线程时（`MANUAL`、设备丢失）由属主收拾。
- **丢掉缓冲重来**（定位、换输出、回到 1 倍、设备恢复）：前一首的解码器留到 `ITEM_STARTED` 之后，它回到听到的位置，下一首退回自己的开头。
- **混音输出上的流一律是浮点**。第 1 步里从 `BITPERFECT` 换回混音输出后，流仍是文件的整数格式，下一首可能写不进去。现在由播放器转换（16、24 位无损），增益也在这里乘。

## 规格没写、这次定下的

都写进了 `RFC-0036` 和头文件注释。

1. 下一首在后台线程上打开，不是工作线程（RFC 原文不同，已修订）。
2. `ITEM_RELEASED` 排在同一个事件队列里，保持次序，队列满时丢别的（RFC 原文是“另外存放”，已修订）。
3. 增加 `lnv_media_player_item_desc_default()`。仓库检查要求每个 `Desc` 都有。
4. 没有排下一首时 `clear_next` 返回 `LNV_ERR_PRECONDITION`。
5. 当前项目到了结尾、下一首还没有准备好：等着，状态不变，准备好后从它的开头放。
6. 排队、设置或取消范围时，缓冲里已经有不要的那一轮，就丢掉重来，听得到几十毫秒的停顿。
7. 已经过了 B 点的范围不会挡住下一首。
8. 下一首解码到一半出错：听到它时才报 `ERROR`。一点声音都没有给出的，发 `ITEM_FAILED`。
9. 片段与字幕、视频轨，下一首与视频轨、关掉声音，互相排斥，返回 `LNV_ERR_UNSUPPORTED`。
10. 应用关掉了视频（`select_video_track(UINT32_MAX)`）之后，有画面的文件也可以排队，只放声音；`open`、`open_item` 会把视频重新打开。

## 独立审查

由没有参与编写的子代理做：约 2500 组固定种子的随机操作，拿模型逐个样本对照听到的声音，竞争的部分在 TSan 下跑；接缝、归属、组合操作都没有查出错。定向用例查出四处，都已改好，每处先有失败的用例：

1. 换输出后重来时，工作线程读的是旧文件，`close` 却取消新的那个，要等到旧文件的读取自己返回（`close_while_the_item_before_is_read`）。
2. 没有输出时再选一次音轨，下一首一开始就 `ENDED`（`track_selected_again_without_output`）。
3. `LOOP` 时，比缓冲短的下一首放完一轮后定位失败，被当成“一点都没有听到”（`short_item_that_cannot_loop`）。
4. `set_loop_range(1000000000, INT64_MIN)` 溢出后返回 `LNV_OK`（`loop_range_that_is_refused`）。

复核这些修改时又查出两处，也已改好：

5. 等着的是不能定位的流，换到 `BITPERFECT` 又在播放器处理之前换回来，它从第 2048 帧开始放（`queue_a_stream_and_bitperfect_and_back`）。
6. 没有输出时 `select_audio_track` 不增加 `generation`，是上面第 2 条的修改带来的（`track_selected_again_without_output`）。

`media.h` 写得不准的也改了：几个项目用同一个源时，最后一个 `ITEM_RELEASED` 之后源才空出来；哪些错误让旧文件继续放；换到 `BITPERFECT` 时排着的项目要重新打开；被 `close` 取消的源不能再用；比约 0.4 秒短的项目后面可能排不进下一首；不能定位的源读过以后再排，播放器认不出来，只会放出一小段。

审查用的随机用例还没有收进仓库，第 3 步（重叠）时一起做：模型在接缝那一点和重叠的片段上还有几处误报要先消掉。

## 测试

`tests/media/test_media_player_transport.c` 新增 61 个测试。全部用离线输出，文件的每一帧带着曲目号和帧号，逐样本比较。对应 `RFC-0036` §8：

| §8 | 测试 |
|---|---|
| 1 无缝（同格式） | `queue_is_seamless`、`queue_of_many`、`queue_parts_of_one_file`、`queue_at_another_rate`、`queue_short_items`、`queue_with_wrong_lengths` |
| 3 时机 | `queue_at_the_last_moment`、`queue_from_a_slow_server`、`queue_while_paused_at_the_end` |
| 4 定位 | `queue_and_seek`、`seek_after_the_next_began`、`owner_acts_while_the_next_is_placed` |
| 5 事件 | 每个用例末尾的 `tq_check_handover_`，`queue_releases_are_not_lost`、`queue_and_close` |
| 6 直通 | `queue_bitperfect`、`gain_and_bitperfect` |
| 7 换输出 | `queue_and_output_change`、`queue_and_a_slow_output_change`、`queue_and_bitperfect_before_it_is_open` |
| 8 TSan | `queue_over_and_over`（真实线程，随机排队、取消、定位、变速、换输出）、`restart_behind_the_seam` |

第 8 条的“混音回调 0 次分配”没有新测试：混音器没有改。

| 测试组 | Windows（MSVC Debug） | Linux ASan+UBSan | Linux TSan |
|---|---|---|---|
| `media.player.` | 165 | 164 | 164 |
| `media.feeder.` | 15 | 15 | 15 |
| `media.decode.` | 31 | 31 | 31 |
| `media.video.` | 24 | 没有跑 | 没有跑 |
| `media.meta` | 没有跑 | 7 | 7 |

失败都是 0。Linux 的数字是最后一次修改（上面第 5、6 条）之前的。Windows 上还跑了音频的离线组：`bitperfect` 2、`clock` 11、`resampler` 1、`concurrency` 3、`dsp` 7、`analysis` 4、`core` 12（不含打开真实声卡的那个），全部通过。不带音频模块（`MEDIA=ON`、`AUDIO=OFF`）在 Linux 上用 gcc 和 clang 的 Release 编译过，`media.player.` 17 个通过。`lnv_all_cpp_unity`、`lnv_amal_full` 编译通过。NDK r30 的 clang 语法检查（`arm64-v8a`，`-Wconversion -Werror` 等）通过：`media_player.c` 按 C 和 C++，测试文件按 C。

先写测试：第一批 38 个对着未实现的函数全部失败。写完后故意改坏 67 处，普通测试发现 57 处，1 处靠 TSan 发现，其余 9 处改了也没有可观察的差别（或只差 1 纳秒、只是更慢）。

## 用的时候会看到的

- 没有声音（速率放不出来）时换了输出，之后应用又一直不调用播放器：新的流要由属主重置，工作线程等着它。应用的第一次调用看到的仍是前一首，停在末尾；实测 1 毫秒后的下一次调用就是下一首，时间也对。
- 没有声音又循环、源定位很慢时，位置停在曲目末尾，定位完成后继续。
- 定位很慢的源上，回到 A 点、去同一文件里不相邻的片段，都可能有停顿：定位要在缓冲放完之前（约 0.3 秒）做完。写在头文件里，不做缓存。

## 没有测的

- 真实声卡。
- macOS、Android、iOS（只用 NDK 的 clang 做过语法检查）。
- 定位很慢的格式和源上的 A–B 循环有没有停顿、停多久。
- `lnv_audio_rt_probe`（混音回调的分配次数）没有重跑：混音器没有改。
