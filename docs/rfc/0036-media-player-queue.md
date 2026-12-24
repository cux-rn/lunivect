# RFC-0036 · `LnvMediaPlayer` 的播放队列：无缝接歌、交叉淡化、曲目片段与直通输出

- **状态**：Accepted（2026-12-23，Claude，负责人授权决定技术方向）
- **任务**：`T5-OPUS-P`
- **关联文档**：`RFC-0012`（音频引擎）、`RFC-0013`（解码与供流器）、`RFC-0019`（播放器）、`docs/architecture/08-threading.md`、`KI-310`

---

## 1. 动机

音乐播放器用 `LnvMediaPlayer` 时缺这几样：

1. **没有“下一首”**。`open` 一次只能放一个源。无缝接歌只有 `LnvMediaAudioFeeder` 能做，用了它就没有播放器的状态、时钟和事件。
2. **`BITPERFECT` 输出没有声音**。`RFC-0019` §5.3 规定输出为 `BITPERFECT` 时一律静音，1 倍速也一样。这条是为了不让变速处理改动样本，但 1 倍速本来就不需要处理。
3. **不能换输出设备**。输出在 `create` 时定死，用户换声卡时只能销毁播放器重来。
4. **不能只放文件的一段**。整轨 CUE 的每一首都是同一个文件里的一段；A–B 循环也是。
5. **不能逐曲调音量**。ReplayGain 的增益必须正好在接缝处切换，应用从外面调 `set_volume` 会晚几十毫秒。

## 2. 范围

包括：排一首下一首、无缝接歌（含不同格式）、交叉淡化、片段、逐曲增益、A–B 循环、`BITPERFECT` 1 倍速出声、运行中换输出。

不包括：

- 多于一首的队列。播放顺序、随机和重复是应用的事；播放器只需要提前知道一首。
- 按节拍对齐。应用算出重叠多久，播放器照做。
- 视频之间的无缝衔接。选中了视频轨的项目不能排队，见 §3.2。

## 3. 播放器 API

### 3.1 项目

```c
typedef uint32_t LnvAudioFadeCurve;
#define LNV_AUDIO_FADE_EQUAL_POWER 0u /* constant loudness for unrelated material */
#define LNV_AUDIO_FADE_LINEAR      1u /* constant level for material that is the same on both sides */

typedef struct LnvMediaPlayerItemDesc {
    uint32_t          size;       /* = sizeof(LnvMediaPlayerItemDesc) */
    uint64_t          item_id;    /* the app's own number; comes back in events and positions */
    int64_t           start_ns;   /* the part of the source to play, e.g. one track of a CUE sheet */
    int64_t           end_ns;     /* exclusive; 0 = the end of the source */
    float             gain;       /* linear, e.g. ReplayGain; 1.0 = unchanged; [0, 16] */
    int64_t           overlap_ns; /* fade over from the item before for so long; 0 = no gap, no fade; [0, 30 s] */
    LnvAudioFadeCurve curve;
} LnvMediaPlayerItemDesc;

LnvMediaPlayerItemDesc lnv_media_player_item_desc_default(void); /* the whole source, gain 1, no overlap */

LnvResult lnv_media_player_open_item(LnvMediaPlayer *player, LnvMediaSource *source, const LnvMediaPlayerItemDesc *desc);
LnvResult lnv_media_player_queue_next(LnvMediaPlayer *player, LnvMediaSource *source, const LnvMediaPlayerItemDesc *desc);
LnvResult lnv_media_player_clear_next(LnvMediaPlayer *player);
```

后三个函数都只能在 owner 线程调用。`open(player, source)` 等于用默认描述调用 `open_item`。

- **时间换算成帧时四舍五入**。CUE 的 1/75 秒在 44.1 kHz 下正好是 588 帧，换成纳秒后截断会少一帧。
- **播放器里的所有时间都从 `start_ns` 算起**：`position`、`duration_ns`、`seek`、循环范围、事件。应用不用为 CUE 曲目另做加减。
- **选中了视频轨或字幕的项目**，`start_ns` 与 `end_ns` 必须为 0，否则返回 `LNV_ERR_UNSUPPORTED`。反过来，正在放片段时不能再选视频轨或字幕；排了下一首时不能选视频轨，也不能关掉声音。
- `open_item` 忽略 `overlap_ns` 和 `curve`。

### 3.2 排下一首

- 同时最多排一首；已经有一首时返回 `LNV_ERR_BUSY`。要换，先 `clear_next`。
- 可以在 `READY`、`PLAYING`、`PAUSED`、`BUFFERING` 时排。当前项目的结尾已经交给音频引擎后返回 `LNV_ERR_PRECONDITION`，不接收 `source`；这时等 `ENDED`，再用 `open_item`。
- 解码器在后台创建和预读，owner 线程不做 IO。工作线程要不停地给当前项目供声音，而打开文件可能卡在网络上，所以另起一个短命的线程，只碰这一首，做完就退出（2026-12-23 修订，原来写的是在工作线程上做）。打不开时发 `ITEM_FAILED`，当前项目不受影响，可以再排别的。
- 到了结尾下一首还没有准备好，就等着，状态仍是 `PLAYING`；准备好后从它的开头放。应用可以 `clear_next`，然后照常 `ENDED`。
- 下一首在解码中途才出错：已经有声音进了缓冲的，等听到它时报 `ERROR`；一点都还没有的，发 `ITEM_FAILED`。
- `clear_next` 在下一首的声音已经进入环形缓冲后返回 `LNV_ERR_PRECONDITION`（无缝时约为结尾前 0.2 秒，有重叠时从重叠开始起）。
- `source` 可以和当前项目是同一个。片段首尾相接时继续用同一个解码器，不重新定位，因此逐样本连续。不相接时，一个源只有一个读取位置，要等当前项目解码完才能过去；源慢的时候接缝处可能有停顿，不为它做缓存。
- 解码器实际给出的长度和文件头写的不一样时，以解码器为准，接缝在它真正结束的地方。
- 设置了 `LOOP` 时，当前项目放完**正在听的**这一轮就接下一首。缓冲里已经有再下一轮的声音时要丢掉重来，会有几十毫秒的停顿。设置了 A–B 范围（§3.5）时，等范围取消、放到结尾才接；已经过了 B 点的范围不算。
- 当前项目选中了视频轨，或下一个源有视频轨并且应用没有关闭视频，返回 `LNV_ERR_UNSUPPORTED`。

重叠（2026-12-24 补充）：

- 从“当前项目的结尾 − `overlap_ns` × 速率”开始，正好在结尾淡完。排得太晚、准备得慢，或者定位到了这一段里，就马上开始，重叠缩短到当前项目剩下的长度。文件头没有写长度时，解码到头才知道结尾，重叠最多是缓冲里剩下的那些。
- 最多是下一首时长的一半：同时只有两条流、两个解码器，再下一首要等前一首淡完才打开。
- **重叠被缩短时，应用事先查不到实际的长度**，为它加接口不值得。前一首的 `ITEM_RELEASED` 在它淡完之后发出，和 `ITEM_STARTED` 相隔的就是实际的重叠（精度是应用取事件的间隔）。
- 同一个源不能和自己重叠，它只有一个读取位置：返回 `LNV_ERR_UNSUPPORTED`。应用可以为同一个文件再建一个源。
- 没有声音时没有淡化，下一首在重叠开始的那一刻开始；那时还没准备好，就在准备好时从头开始。
- 有重叠或格式不同的下一首在自己的流里，`clear_next` 到它开始前 0.1 秒为止都可以取消。

### 3.3 事件和位置

```c
#define LNV_MEDIA_EVENT_ITEM_STARTED  13u /* item_id is heard from now on; position and duration are its own */
#define LNV_MEDIA_EVENT_ITEM_RELEASED 14u /* the player no longer uses the source of item_id */
#define LNV_MEDIA_EVENT_ITEM_FAILED   15u /* the queued item will not be heard; error says why */
```

`LnvMediaPlayerEvent` 和 `LnvMediaPosition` 各增加一个 `uint64_t item_id`。

- `ITEM_STARTED` 在下一首**被听到**时发出，不是在解码时；有重叠时是重叠的开始。`generation` 同时加一。
- **所有权**：播放器借用 `source`，直到 `ITEM_RELEASED` 被取走，或 `open`、`open_item`、`close`、`destroy` 返回。这四个函数和现在一样先停下工作线程，返回后不再使用之前的任何一个 `source`，所以**不为它们发 `ITEM_RELEASED`**，还没有取走的也一并丢掉。
- 事件队列满时会丢最早的事件，但跳过 `ITEM_RELEASED`：它仍按次序排在队列里，最多 4 个；满 4 个没有取走时 `queue_next` 返回 `LNV_ERR_BUSY`。
- **没有声音时**（没有输出、速率放不出来），“被听到”按单调时钟算。
- 其他情况下，每个被 `queue_next` 接受的项目恰好得到一次 `ITEM_RELEASED`：正常放完、打不开、被 `clear_next` 取消。用 `open_item` 打开的项目，在接到下一首之后同样得到一次。

### 3.4 定位、暂停、变速

- `seek` 作用于正在听到的项目。下一首的声音已经在缓冲里时丢掉重来，之后仍会接上。
- 丢掉缓冲重来（定位、换输出、速率回到 1 倍、设备恢复）总是回到正确的那一首：前一首的解码器留到 `ITEM_STARTED` 之后，它定位到听到的位置，下一首退回自己的开头。同时最多两个解码器；被 `clear_next` 取消、却还卡在读取里的项目，它的线程和解码器留到那次读取返回。
- **下一首不能定位，而它的声音已经在缓冲里又必须丢掉**（定位、换输出）时，它回不到开头：发 `ITEM_FAILED`，`error` 为 `LNV_ERR_UNSUPPORTED`，当前项目放到结尾。速率回到 1 倍不为此丢掉它，变速器以 1 倍留着，和当前源不能定位时一样。
- 重叠期间，`ITEM_STARTED` 已经发出，所以 `seek` 作用于新的一首，旧的一首在 5 ms 内淡出。重叠期间换输出、速率变到放不出声音，也只有新的一首继续（2026-12-24 补充）。
- 重叠期间速率回到 1 倍，变速器留到淡完才拿掉：拿掉它要从听到的位置重来，会打断淡化（2026-12-24 补充）。
- `pause`、`set_rate`、`set_volume` 对两首同时生效。`overlap_ns` 按输出时间算，变速不改变重叠的长度。

### 3.5 A–B 循环

```c
LnvResult lnv_media_player_set_loop_range(LnvMediaPlayer *player, int64_t start_ns, int64_t end_ns);
```

播放到 `end_ns` 就无缝回到 `start_ns`，每一轮 `generation` 加一。`(0, 0)` 取消。范围短于 50 ms、超出项目或源不能定位时返回错误。当前位置在 `end_ns` 之后时先放到结尾，不强行跳回。

- 范围属于当前项目，换到下一首就没有了。
- 同时设置了 `LOOP` 时范围优先；取消后整曲循环重新生效。过了 B 点才设的范围，在整曲循环回到开头后生效。
- 只有声音时无缝。解码器要在听到 B 点之前 0.2–0.4 秒内回到 A 点，定位更慢的源会有停顿。有画面时用定位回到 A 点，和影片的 `LOOP` 一样会停一下。
- 设置或取消时，如果缓冲里已经有 B 点之后（或下一轮）的声音，要丢掉重来，会有几十毫秒的停顿。

### 3.6 输出

```c
LnvResult lnv_media_player_set_audio_output(LnvMediaPlayer *player, LnvAudioOutput *output, LnvAudioBus bus);
```

- 任何状态都可以调用。播放器从听到的位置继续，状态不变，排好的下一首保留。返回后不再使用旧输出。`output == NULL` 表示没有声音。
- 新输出不接受当前格式时返回错误，播放器保持旧输出。
- `LnvMediaPlayerDesc` 增加 `LnvAudioBus audio_bus`（`{0}` 为主总线），应用可以把均衡器等 DSP 挂在这条总线上。

### 3.7 `BITPERFECT`

- 速率为 1 时**正常出声**，音频时钟为主时钟。速率不为 1 时保持原来的行为：静音并发 `AUDIO_MUTED_FOR_RATE`。修订 `RFC-0019` §5.3。
- `set_volume` 的值不为 1 时返回 `LNV_ERR_PRECONDITION`；应用改用硬件音量。音量已经不是 1 时，`set_audio_output` 换到这种输出同样返回它，免得小音量突然变成满音量。`set_muted` 可用。
- `gain` 不为 1 的项目不能在这种输出上打开（`LNV_ERR_UNSUPPORTED`），打开或排着这样的项目时也不能换到这种输出（`LNV_ERR_PRECONDITION`）。排着的下一首有重叠时也一样；格式不同的，换过去之后随 `ITEM_FAILED` 报告（2026-12-24 补充）。
- `queue_next` 只接受格式相同、`gain == 1`、`overlap_ns == 0` 的项目，否则返回 `LNV_ERR_UNSUPPORTED`；要打开解码器才知道格式不同时，随 `ITEM_FAILED` 报告。应用在 `ENDED` 之后先 `lnv_media_player_close`，按新格式重开输出，用 `set_audio_output` 换上，再打开下一首（2026-12-23 修订：旧文件还开着时，新输出不接受它的格式，按 §3.6 会返回错误）。声卡切换采样率本来就有停顿，这里不假装无缝。

## 4. 音频引擎：两条流的衔接

格式相同且没有重叠时，两首写进**同一条流**，不需要引擎的新功能，变速和限幅的状态也不断。其他情况用第二条流：

```c
typedef struct LnvAudioStreamFollowDesc {
    uint32_t          size;
    uint64_t          prev_frame; /* source frame of `prev`, counted since its last seek_reset or stop, at which `next`
                                   * begins; UINT64_MAX = after the last sound of `prev` */
    int64_t           overlap_ns; /* on the output clock, [0, 30 s]; 0 with UINT64_MAX */
    LnvAudioFadeCurve curve;
} LnvAudioStreamFollowDesc;

LnvResult lnv_audio_stream_follow(LnvAudioOutput *output, LnvAudioStream next, LnvAudioStream prev,
                                  const LnvAudioStreamFollowDesc *desc);
```

- **精度**：`next` 从正确的输出帧开始，误差不超过 1 帧，不受回调块边界影响。`next` 的重采样器延迟在开始之前补上，接缝处没有静音帧。
- **`UINT64_MAX`**：等 `prev` 的重采样、变速和限幅把存着的声音放完，再开始。
- **重叠**：混音器给两条流各乘一条曲线，与各自的音量相乘。重叠结束时 `prev` 进入 `ENDED`。`prev` 提前结束时 `next` 仍按曲线走完。
- `next` 在开始之前是 `PAUSED`，已经可以写入。开始时环里没有数据按欠载处理。
- `prev` 定位、停止或销毁时，还没有开始的衔接取消，`next` 保持 `PAUSED`。
- 暂停时应用要暂停两条流。两条命令可能落在相邻的回调块里，重叠会偏移最多一个块；听不出来，不为此增加成组命令。
- `BITPERFECT` 返回 `LNV_ERR_PRECONDITION`。
- 实时路径：不分配、不加锁。曲线用旋转递推计算，每个块开始时重新归一，不逐帧调用 `sinf`。

实现时补上的（2026-12-24 修订；头文件注释里都有）：

- `prev_frame` 对应的输出帧不是整数时，取第一个不早于它的输出帧。
- `UINT64_MAX` 靠 `lnv_audio_stream_mark_eos` 知道哪里是结尾。给了 `prev_frame`，结尾却先到（文件头写长了），就从结尾接上；`prev` 已经 `ENDED` 时马上开始。
- `next` 上有限幅或 Stretch 时，提前它们存着的那么多帧开始喂，接缝处就没有空档。结尾知道得太晚时能提前多少算多少。
- `next` 从第一帧起就是目标音量，没有 5 ms 淡入。没有重叠时 `prev` 停在 `prev_frame`，环里剩下的不放；之后它一直是 `ENDED`，`play` 不起作用，直到 `seek_reset` 或 `stop`。
- `next` 停止或销毁也取消；`next` 定位不取消，它还没有出声，只是换了要放的内容。重叠中定位或停止一条流，它脱离曲线，另一条照走。
- 等待期间暂停 `next`：到了时候不出声，`play` 之后从头放。应用因此可以随时把两条流一起暂停、一起继续。
- 一条流后面只能有一条在等（`LNV_ERR_BUSY`），可以排成链，不能排成环。`prev` 已经读过 `prev_frame` 返回 `LNV_ERR_PRECONDITION`；检查之后、命令生效之前刚好读过，`next` 在下一块开始，最多晚约一块。对同一个 `next` 再调用一次，代替前一次。
- 再用一条已经 `ENDED` 的流：`stop` → 写 → `follow`。先 `seek_reset` 会让它马上变成 `PLAYING`，写进去的新内容可能提前响。`next` 已经 `ENDED`（自己放完或被接替）而没有 `stop` 或 `seek_reset`，返回 `LNV_ERR_PRECONDITION`；检查之后、命令生效之前刚好结束，它保持 `ENDED`，衔接不生效。
- 增加 `lnv_audio_stream_follow_desc_default()`（仓库检查要求每个 `Desc` 都有），`desc` 为 `NULL` 时用它。`LnvAudioFadeCurve` 从 `media.h` 搬到 `audio.h`。

## 5. 资源

- 没有排下一首时，内存和 CPU 与现在相同。
- 排了之后多一个解码器；走第二条流时再多一个 200 ms 的环。`ITEM_RELEASED` 之前释放。
- 只用音频引擎、不用 Media 的程序，只增加 `lnv_audio_stream_follow` 的混音代码。实现时看 `Perf and size report`（`tools/bench/size_diff.py`）的增量，超过 3 KB 要说明原因。

## 6. 兼容性

- `open`、`create` 的现有用法不变，除 §3.7：以前在 `BITPERFECT` 上静音的程序现在会出声。
- `LnvMediaPlayerEvent`、`LnvMediaPosition`、`LnvMediaPlayerDesc` 增加字段。三者都是 `experimental`，按 `docs/api/01-c-api-conventions.md` 可以改；`Desc` 靠 `size` 识别旧布局。

## 7. 备选方案

- **播放器自己管整个播放列表**：应用要的随机、重复、插播各不相同，播放器会越做越大。只提前一首就足以做到无缝。
- **不同格式时重采样到第一首的格式**：省一条流，但第二首会按第一首的采样率放，44.1 kHz 之后的 96 kHz 就丢了高频，而且要在播放器里再放一个重采样器。
- **交叉淡化在解码侧做**（Opus 现在的做法，只支持格式相同的曲目）：重叠之后两首混在一个环里，不能单独定位或取消。
- **`BITPERFECT` 下自动重开输出**：输出是应用创建的，可能还有别的流在用，播放器不能替它关掉。

## 8. 测试

用离线输出和自带帧号的生成文件，不靠耳朵判断。

1. 无缝：同格式、同一文件的相邻片段（CUE，588 帧整数倍）逐样本连续；44.1→48、48→96、单声道→立体声，接缝误差不超过 1 帧。块大小取 64、441、1024，接缝落在块的开头、中间和末尾。
2. 重叠：等功率曲线下，两段不相关噪声的功率变化不超过 0.5 dB；线性曲线下同一段信号的电平不变。
3. 时机：在结尾前 5 s、300 ms、50 ms、1 ms 排队和取消；要么完整接上，要么返回错误，没有第三种结果。
4. 定位：结尾前 300 ms 内、重叠期间、接歌之后立即定位。
5. 事件：上面每种情况里，每个 `item_id` 恰好一次 `ITEM_RELEASED`，被 `open_item`、`close` 结束的一次也没有；事件队列塞满时也一样。
6. `BITPERFECT`：离线整数输出与源文件逐字节相同，跨过接缝也相同。
7. 换输出：播放、暂停、缓冲、重叠期间各换一次；位置误差不超过一个设备周期。
8. 混音回调 0 次分配（`lnv_audio_rt_probe`）；TSan 下边播边排队、取消、定位、换输出。

## 9. 实现顺序

1. `BITPERFECT` 1 倍速出声、`set_audio_output`、`audio_bus`、`item_id`。
2. 同一条流上的下一首、片段、逐曲增益、A–B 循环。
3. `lnv_audio_stream_follow`、不同格式的无缝、交叉淡化。

每一步一个 PR，前两步不改混音器。

### 以后再做

- **手动切歌的交叉淡化**（2026-12-24）：需要一个“现在就切到已经排好的下一首”的接口，可以带重叠时长。现在只有自动接歌会淡化；手动切歌用 `open_item`，它忽略 `overlap_ns`，直接换。

## 10. 未决问题

无。实现中发现与现实冲突的地方，先写测试，再修订本文。
