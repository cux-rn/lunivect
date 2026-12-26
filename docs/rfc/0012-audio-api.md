# RFC-0012: Audio 模块公共 API（设备输出、四种播放模式、内容时钟与 DSP）

- 状态：Accepted（2026-12-09，Claude；完成全部 3 项未决问题定稿与 16 项审查意见修改；待 PR #106 合并后按 `T3-AUD-01` / `T3-AUD-02` 实现）
- 作者：Neon
- 审查者：Claude（2026-12-09 审定，含 3 项未决问题决定与 16 项审查修改）
- 关联任务 / ADR：`T3-RFC-01`、`T3-AUD-01`、`T3-AUD-02`、`T3-VAL-01`；`ADR-0013`（Accepted，miniaudio 低层设备层 `MA_NO_DECODING` + 薄平台补丁）、`ADR-0014`（Accepted，Signalsmith Stretch + KISS FFT）；`docs/multimedia/02-audio.md`、`docs/multimedia/01-time-and-clocks.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`

---

## 动机

`ADR-0013` 与 `ADR-0014` 已定下 Audio 模块的底层实现策略：
- **Audio 与 Media 彻底解耦**：Audio 仅编译 `miniaudio 0.11.26` 低层设备层（`MA_NO_DECODING`）+ 薄平台时钟/独占补丁 + `Signalsmith Stretch 1.4.0` + `KISS FFT 131.2.0` + 高质量重采样器（见 §3.4）+ 自研 C17 DSP/分析，**不包含任何音频文件解码器**；应用可直接喂入 PCM（或由 Media 解码线程持续推入 PCM 环）；
- 在 `T3-AUD-01` 与 `T3-AUD-02` 开工前，必须冻结 `include/lunivect/audio.h` 的公共 C17/C++17 API：
  1. 明确系统对象、生成式句柄（及 `07-memory-and-lifetime.md` 的标签分配）与线程归属（含固定槽位表与 feeder 生命周期前提）；
  2. 将实时线程契约（禁止/允许项、三条无锁 SPSC 环、无竞态 `seek_reset`、编译扁平混音图与 epoch 回收）规范化并可由 CI 探针自动验证；
  3. 明确四种互斥播放模式（`BITPERFECT`/`STANDARD`/`LOW_LATENCY`/`CREATIVE`）的格式协商、各平台真实能力边界、`BITPERFECT` 直通定义、硬件音量接口与错误码语义；
  4. 定义与 Core `LnvClockMap`、Animation `LNV_ANIM_CLOCK_CONTENT` 对接的内容时钟 `LnvAudioPosition`（含变速历史环插值、`generation` 与设备/DSP 延迟补偿）；
  5. 定义无缝播放、混音总线、DSP（10 段/参数 EQ、前视限幅、独立变速变调）、分析抽头（频谱/电平）以及非实时波形金字塔与 BPM 检测接口。

全部新声明位于 `include/lunivect/audio.h`，标 `@stability experimental`，依赖 Core（不依赖 GPU / Platform / UI / Media）。

---

## 范围

| 部分 | 本 RFC | 延后 / 归属他处 |
|---|---|---|
| `LnvAudioEngine`、设备枚举（`id[256]`）、离线确定性渲染后端 | 完整定义 | — |
| `LnvAudioOutput`、4 种模式与 `BITPERFECT` 严格校验、硬件音量、断连/跟随默认策略、信号链透明报告 | 完整定义 | — |
| `LnvAudioStream`（PCM 推环、无竞态 `seek_reset`、同格式无缝播放）、`LnvAudioPosition` 内容时钟（含变速历史环） | 完整定义 | — |
| `LnvAudioBus`、`LnvAudioDsp`（增益/声像、EQ、前视限幅、Signalsmith Stretch 变速变调） | 完整定义 | — |
| `LnvAudioTap`（只读无锁频谱分析抽头、KISS FFT 频谱、Peak/RMS 电平） | 完整定义 | — |
| 非实时波形峰值金字塔与自研 BPM 检测 | 完整定义 | — |
| 高质量重采样器第三方选型与入库（如 SpeexDSP resampler） | 质量目标与选型建议（§3.4） | 另写 `ADR-0016` 获批后入库 |
| 文件容器解封装、WAV/FLAC/MP3/Opus/Vorbis/AAC/ALAC 解码、标签/封面元数据 | 不定义（归 Media） | `ADR-0015` / `RFC-0013` |
| Android USB `AudioMixerAttributes` BITPERFECT 路径 | Phase 3 返回 `LNV_ERR_UNSUPPORTED` | Phase 4+（已登记 `feature-matrix.md`） |
| 录音/采集输入、空间 3D HRTF 声场、MIDI / 合成器 | 不定义 | Phase 5+ |

---

## 详细设计

### 一、对象、句柄标签与线程模型

#### 1.1 系统对象与生成式句柄

```c
typedef struct LnvAudioEngine LnvAudioEngine; /* system object: Context-bound, device registry */
typedef struct LnvAudioOutput LnvAudioOutput; /* system object: one opened output device (or offline sink) */

typedef struct LnvAudioStream { uint64_t id; } LnvAudioStream; /* generational handle; {0} = none */
typedef struct LnvAudioBus    { uint64_t id; } LnvAudioBus;
typedef struct LnvAudioDsp    { uint64_t id; } LnvAudioDsp;
typedef struct LnvAudioTap    { uint64_t id; } LnvAudioTap;

/* Handle tag partition inside 0x60..0x6F (07-memory-and-lifetime.md §1):
 *   Audio: 0x60..0x67
 *   Media: 0x68..0x6F (reserved for RFC-0013)
 */
#define LNV_HANDLE_TAG_AUDIO_STREAM 0x61u
#define LNV_HANDLE_TAG_AUDIO_BUS    0x62u
#define LNV_HANDLE_TAG_AUDIO_DSP    0x63u
#define LNV_HANDLE_TAG_AUDIO_TAP    0x64u
```

- **句柄标签修订**：本 PR 同步更新 `docs/architecture/07-memory-and-lifetime.md` §1，将原先合并的 `Audio/Media 0x60–0x6F` 细分为 `Audio 0x60–0x67` 与 `Media 0x68–0x6F`（与 `RFC-0011` 拆分 `Render2D`/`UI` 相同做法）。
- **显式对象参数**：所有句柄操作函数均显式传入所属 `LnvAudioOutput *`（遵守 `ADR-0007` 零全局表规则），跨 `LnvAudioOutput` 传错句柄返回 `LNV_ERR_STALE_HANDLE`。
- **固定槽位流表与 feeder 生命周期前提（防扩容竞争与 UAF）**：
  1. `LnvAudioOutput` 内部在打开时一次性**预分配固定数组** `streams[LNV_AUDIO_MAX_STREAMS]`（共 64 个槽位，生命周期内基址永不移动、不扩容）；每个槽位的 `generation` 字段由属主线程以 `memory_order_release` 更新、由 `[feeder-thread]` 以 `memory_order_acquire` 原子读取并校验，从而消除"属主线程增删其他流导致句柄表扩容数据竞争"的风险。
  2. `lnv_audio_stream_destroy(output, stream)` 的**强制调用前提**是该流的 `[feeder-thread]` 已经停止调用 `write_pcm` / `writable_frames` / `mark_eos`；`lnv_audio_output_close(output)` 的强制前提是全部流的 feeder 均已停止。Epoch 延迟回收保护音频线程，而 feeder 与属主线程之间的同步由调用方（如 join/fence 停止解码线程）保证。**Debug 构建**在每个流槽位维护原子在途计数 `feeder_in_flight`（进入 feeder 函数递增、退出递减），`lnv_audio_stream_destroy` 与 `lnv_audio_output_close` 检测到 `feeder_in_flight != 0` 时立即触发断言（"写入中销毁"检测）。
- **销毁顺序**：销毁 `LnvAudioOutput` 自动停止设备并回收其下全部未显式销毁的 Stream/Bus/DSP/Tap；销毁 `LnvAudioEngine` 前必须先销毁其创建的全部 `LnvAudioOutput`（否则 Debug 断言、Release 记错并清理）。

#### 1.2 线程归属规则（`08-threading.md`）

| 线程类别 | 允许调用的接口 | 约束 |
|---|---|---|
| **`[owner-thread]`**（Context 属主线程） | 全部创建/销毁、设备枚举、输出开关、硬件音量、流控制（play/pause/stop/seek_reset）、图拓扑与 DSP 参数修改、`lnv_audio_output_poll`、`lnv_audio_stream_position`、`lnv_audio_tap_read_meter`、`lnv_audio_tap_read_spectrum`、`lnv_audio_output_render_offline` | Debug 构建做属主线程断言，违规返回 `LNV_ERR_WRONG_THREAD` |
| **`[feeder-thread]`**（每条流唯一写线程，可为解码线程或属主线程） | `lnv_audio_stream_write_pcm`、`lnv_audio_stream_writable_frames`、`lnv_audio_stream_mark_eos` | SPSC 严格单写者；并发多写者属未定义，Debug 检出并发写并返回 `LNV_ERR_PRECONDITION`；必须先于 `stream_destroy`/`output_close` 停止调用 |
| **`[any-thread]`** | 离线纯计算与流式构建函数（`lnv_audio_waveform_builder_*`、`lnv_audio_waveform_*`、`lnv_audio_bpm_detect`、`lnv_audio_position_at`） | `LnvContext` 分配器本身线程安全（`07-memory-and-lifetime.md` / `LnvAllocator` 契约），错误仅通过每线程槽与 `LnvResult` 返回；同一 `LnvAudioWaveformBuilder *` 实例不可并发调用，已完成的 `const LnvAudioWaveform *` 不可变可任意线程并发读 |
| **`[audio-thread]`**（设备回调线程，系统实时优先级） | **不对外暴露任何公共回调注册接口**（全部由模块内部确定性扁平图执行） | 遵守 §二强制实时契约 |

- **`lnv_audio_tap_read_*` 线程归属统一决定**：`lnv_audio_tap_read_meter` 与 `lnv_audio_tap_read_spectrum` **仅允许在 `[owner-thread]` 调用**（与 `LnvAudioTap` 销毁在同一线程，彻底避免跨线程读写抽头槽位竞态；按 `ADR-0014` 实测，1024 点 KISS FFT 单次仅 6.38 µs、2048 点约 13 µs，完全在 UI 帧预算内）。

---

### 二、实时线程契约、三条无锁环与 Epoch 回收（规范性）

#### 2.1 音频回调线程强制规则

在设备回调函数执行期间（以及离线探针模式下模拟的 `[audio-thread]` 期间）：
- **绝对禁止**：
  1. 任何堆分配或释放（`LnvAllocator`、`malloc`/`calloc`/`realloc`/`free`、C++ 全局 `operator new`/`delete`）；
  2. 任何可能阻塞的锁或同步原语（`mutex`、`rwlock`、`condvar`、`semaphore`、系统堆锁、日志锁）；
  3. 任何字符串格式化或日志输出（`printf`、`snprintf`、`lnv_log_*`）；
  4. 任何文件/网络/IPC IO 或可能阻塞的 OS API；
  5. 等待 UI、GPU、解码或工作线程；
  6. 无界循环或 C++ 异常抛出。
- **明确允许**：
  1. 读写设备开启或图编译阶段已预分配的内存；
  2. 基于 C11 `<stdatomic.h>` `acquire`/`release` 内存序的无锁 SPSC 环形缓冲读写；
  3. 原子加载最新混音图快照与原子发布已完成的 `epoch`；
  4. 有界确定性 DSP 计算（增益斜坡、双二阶级联 EQ、固定前视缓冲限幅器、高质量多相重采样、预配置完成的 `Signalsmith Stretch::process()`）。

#### 2.2 三条无锁 SPSC 环与无竞态 Seek

1. **命令环（Owner → Audio）**：固定 POD 槽位（默认 512 槽，不扩容）。承载单流控制（`PLAY`/`PAUSE`/`STOP`/`SEEK_FLUSH`）、标量参数平滑目标（音量/声像/静音、EQ 系数、变速/变调目标值）以及新编译混音图指针的切换请求。环满时（正常帧率下不会发生）返回 `LNV_ERR_BUSY` 由属主线程下帧重试，**永不阻塞音频线程**。
   - **无竞态 `SEEK_FLUSH` 契约**：调用 `lnv_audio_stream_seek_reset(output, stream, new_content_ns)` 前，feeder 必须已暂停推送旧位置帧。`seek_reset` 在属主线程以 `memory_order_acquire` 读出该流 PCM 环当前的单调写游标 `flush_to_write_pos`，并将 `(SEEK_FLUSH, stream, flush_to_write_pos, new_content_ns, new_generation)` 投递到命令环。**feeder 在 `seek_reset` 返回后可立刻开始写入新位置 PCM**；音频线程稍后处理该 `SEEK_FLUSH` 命令时，**仅将读游标推进到 `flush_to_write_pos`**（绝不清空其后已写入的新帧），同时清零该流重采样器/Stretch 内部状态并切换内容时钟锚点与 `generation`。
   - **`STOP` 只丢弃调用之前写入的内容**：与 `SEEK_FLUSH` 相同，命令带着调用时的写游标；之后写入的属于下一次播放。
   - **暂停、恢复与定位的 5 ms 淡变（T5-OPUS-A）**：除 `BITPERFECT` 外，`PAUSE`、`STOP` 与 `SEEK_FLUSH` 切断声音时，该流最后输出的样本值在 5 ms 内线性降到 0（不再取出旧内容，因此上一条“旧位置 0 帧播出”不变）；从 `PAUSED` 恢复以及定位到曲目中间后，新声音在 5 ms 内线性升到原有音量，从新声音离开重采样器和该流的 DSP 时算起。从头开始的曲目不淡入，以免削弱起音。所需状态预先存在流对象里，音频线程不分配内存。
2. **状态/时钟/分析环（Audio → Owner）**：
   - **状态与硬件时钟快照**：每次设备回调结束前发布原子快照（已播放硬件帧计数、平台补丁读得的 `(host_h_ns, device_frame)` 硬件时间戳对、当前完成 `completed_epoch`、各流已播放帧数与欠载计数、主总线 Peak/RMS 电平）；
   - **变速时钟历史环（每流一条，覆盖 ≥ 最大设备延迟 + DSP 延迟）**：见 §四详细规定；
   - **分析抽头 PCM 环（每 `LnvAudioTap` 一条）**：默认 4096–32768 帧可配容量；音频回调将抽头处浮点样本无锁写入该环（**环满时直接丢弃新样本并递增 `dropped_frames`**，永不阻塞）；FFT 在属主线程调用 `lnv_audio_tap_read_spectrum` 时非实时执行。
3. **每流 PCM 数据环（Feeder → Audio）**：
   - 流创建时按 `ring_capacity_frames`（默认 200 ms，如 48 kHz 下 9,600 帧；`LOW_LATENCY` 下可低至 20–50 ms）一次性预分配；
   - `BITPERFECT` 模式下环内直接存放源整数 PCM 字节（`S16` / `S24_PACKED` / `S32`），零浮点转换；其余模式存放交错 `F32`（由写入侧或读取侧转为 `F32` 后送入混音管线）；
   - **欠载行为**：环内可读帧不足时，音频回调补零静音（`BITPERFECT` 补整数 0），递增 `underrun_count` 并通过状态快照上报，绝不等待解码线程。

#### 2.3 扁平混音图与 Epoch 延迟回收

- 每当属主线程增删 Stream/Bus/DSP/Tap 或变更路由拓扑时，在非实时线程分配并编译一份**不可变扁平执行计划**（`LnvAudioGraphSnapshot`：拓扑排序后的固定数组，含已预分配好的中间混音 scratch 缓冲、预配置好的重采样器、`Signalsmith Stretch` 与 EQ 状态指针），赋予单调递增的 `graph_epoch`，经命令环发送给音频线程。
- 音频线程在回调入口以 `memory_order_acquire` 切换到最新已到达的快照，并在回调退出前以 `memory_order_release` 写入 `completed_epoch = current_snapshot->epoch`。
- 旧快照及已销毁的 Stream/Bus/DSP/Tap 底层状态挂入属主线程的延迟回收队列（标记 `retired_epoch`）；调用 `lnv_audio_output_poll(output)` 或关闭设备时，仅释放满足 `completed_epoch >= retired_epoch` 的条目，**全程音频线程零锁且严格防音频线程 UAF**。

---

### 三、格式定义、四种互斥播放模式与重采样目标

#### 3.1 样本格式、`valid_bits` 与 bit-perfect 精确定义

```c
#define LNV_AUDIO_MAX_CHANNELS      8u
#define LNV_AUDIO_MIN_SAMPLE_RATE   8000u
#define LNV_AUDIO_MAX_SAMPLE_RATE   384000u
#define LNV_AUDIO_MAX_STREAMS       64u
#define LNV_AUDIO_MAX_BUSES         16u
#define LNV_AUDIO_MAX_DSPS_PER_NODE 8u
#define LNV_AUDIO_MAX_EQ_BANDS      32u
#define LNV_AUDIO_MAX_FFT_SIZE      16384u

typedef uint32_t LnvAudioFormat;
#define LNV_AUDIO_FMT_UNKNOWN    0u
#define LNV_AUDIO_FMT_S16        1u /* signed 16-bit integer PCM, host endian */
#define LNV_AUDIO_FMT_S24_PACKED 2u /* signed 24-bit packed 3-byte integer PCM, little-endian */
#define LNV_AUDIO_FMT_S32        3u /* signed 32-bit integer PCM, host endian (MSB-aligned when valid_bits < 32) */
#define LNV_AUDIO_FMT_F32        4u /* IEEE 754 32-bit float [-1.0, 1.0] */

typedef struct LnvAudioSpec {
    LnvAudioFormat format;
    uint32_t       sample_rate;
    uint32_t       channels;
    uint32_t       valid_bits;  /* 0 = full container width (16/24/32); e.g. S32 + valid_bits=24 = MSB-aligned 24-bit */
} LnvAudioSpec;

typedef uint32_t LnvAudioMode;
#define LNV_AUDIO_MODE_BITPERFECT  0u /* exclusive integer pass-through; NO resampling, NO DSP/gain/fade */
#define LNV_AUDIO_MODE_STANDARD    1u /* shared system mixer; resampling, full DSP & Stretch allowed */
#define LNV_AUDIO_MODE_LOW_LATENCY 2u /* IAudioClient3 / exclusive event / AAudio low-latency; RT-safe DSP (no Stretch) */
#define LNV_AUDIO_MODE_CREATIVE    3u /* low-latency device config + full DSP & Signalsmith Stretch + multi-bus */
```

- **`valid_bits` 约定**（取消易歧义的 `S24_IN_32`）：
  - `valid_bits == 0` 表示使用容器满位宽（`S16` → 16、`S24_PACKED` → 24、`S32` → 32、`F32` → 32）；
  - `LNV_AUDIO_FMT_S32` 配合 `valid_bits = 24` 明确表示 **32 位容器中的高位对齐（MSB-aligned / 左移满幅）24 位有符号整数**（与 WASAPI `WAVEFORMATEXTENSIBLE::Samples.wValidBitsPerSample = 24` 及 `dr_flac` 24 位输出一致）；
  - 若 `valid_bits` 非 0 且超出容器位宽、`< 8`，或对 `F32` 传 `valid_bits != 0 && valid_bits != 32`，返回 `LNV_ERR_INVALID_ARGUMENT`。
- **bit-perfect 的精确定义**：本框架将 `BITPERFECT` 定义为**送达硬件 DAC 物理流的整数样本数值完全不变**。唯一允许的变换是**无损补零加宽容器**（例如当 DAC 仅暴露 32 位容器时，将 `S16` 左移 16 位低位补零写入 `S32` MSB 容器，或将 `S24_PACKED` 左移 8 位低位补零写入 `S32` MSB `valid_bits=24` 容器，或在 ALSA `S24_LE` 物理格式下做精确对齐映射）；**严格禁止**任何采样率转换、声道重映射、软件增益/淡入淡出、抖动（dither）或会损失有效位精度的浮点往返。

#### 3.2 四种模式的格式协商、各平台真实能力与错误码语义

| 模式 | 设备访问与后端配置 | 格式协商规则 | 失败 / 冲突 / 断连行为 | 混音图与 DSP 约束 |
|---|---|---|---|---|
| **`BITPERFECT`** | **Windows**：WASAPI `AUDCLNT_SHAREMODE_EXCLUSIVE` + `noAutoConvertSRC`；<br>**macOS**：Core Audio `kAudioDevicePropertyHogMode` + `kAudioDevicePropertyNominalSampleRate` + `kAudioStreamPropertyPhysicalFormat` 设为位宽 `≥ valid_bits` 的整数物理格式（仅允许有效位宽 `≤ 24` 经 HAL float32 无损往返；`S32` 满 32 位返回 `LNV_ERR_UNSUPPORTED`）；<br>**Linux**：仅直接 ALSA `hw:CARD=...,DEV=...` 设备算数（`plughw:`、`dmix`、PulseAudio、PipeWire 均返回 `LNV_ERR_UNSUPPORTED`）；<br>**Android**：Phase 3 **一律返回 `LNV_ERR_UNSUPPORTED`**（AAudio 独占不等于 bit-perfect；官方路径需 API 34+ Java `AudioMixerAttributes` 且仅限 USB，留待 Phase 4+，已登记 `feature-matrix.md`） | 打开时必须显式提供目标整数格式（`S16`/`S24_PACKED`/`S32`，传 `F32` 或 `UNKNOWN` 返回 `LNV_ERR_INVALID_ARGUMENT`）、声道数与采样率。初始化后**强制核对**（`ADR-0013` 条件 2）：`internalFormat`、`internalChannels`、`internalSampleRate` 与请求一致（或仅无损补零加宽容器）且数据转换器为直通。流 `source_spec` 必须与已打开输出的 `spec`（采样率、声道及无损容器兼容）一致，不一致时 `lnv_audio_stream_create` 返回 **`LNV_ERR_INVALID_ARGUMENT`**。曲目采样率/格式不同时必须关闭并重开输出，因此 **`BITPERFECT` 下不支持跨格式无缝播放**（同格式无缝支持） | 指定 `device_id` 不存在或系统无播放设备 → `LNV_ERR_NOT_FOUND`；OS/驱动调用失败 → `LNV_ERR_IO`；独占被其他进程占用 → `LNV_ERR_BUSY`；平台不支持（如 Android、macOS 满 32 位 `S32`、Linux 非 `hw:`）或设备不支持该整数格式/采样率、转换器非直通、macOS hog/物理格式设置失败 → **`LNV_ERR_UNSUPPORTED`** 并写诊断；**绝不静默降级**。断连时若策略为 `SWITCH_TO_DEFAULT` 且新默认设备不支持同整数规格或独占失败：**绝不降级**，改为暂停流（保留内容时钟）并派发 `LNV_AUDIO_EVENT_DEVICE_DISCONNECTED` | 仅允许 1 条流（第 2 条返回 `LNV_ERR_PRECONDITION`）；禁止任何 DSP（含 Stretch/EQ/Limiter）、禁止创建子总线、禁止设置流增益 `≠ 1.0` 或声像 `≠ 0.0`（均返回 `LNV_ERR_PRECONDITION`）；音量调节仅能通过 `lnv_audio_output_set_hardware_volume` 走端点硬件音量；暂停直接停输出（无软件淡出）；**允许在主总线挂接只读 `LnvAudioTap`**（严格满足 §3.2 下方三条条件） |
| **`STANDARD`** | 共享系统混音模式（WASAPI 共享 / Core Audio 共享 / PulseAudio-PipeWire / AAudio 共享）；默认系统缓冲，`follow_default_device = true` | `format = UNKNOWN` / `sample_rate = 0` 时采用系统混音原生格式（通常 `F32` / 48 kHz）；流采样率与设备不同时由 §3.4 高质量重采样器转换 | 指定 `device_id` 不存在或无设备 → `LNV_ERR_NOT_FOUND`；OS/驱动初始化或 IO 失败 → `LNV_ERR_IO` | 允许最多 64 条流、16 条总线、EQ、前视限幅、增益平滑（5 ms 斜坡防拉链噪声）、**允许 `Signalsmith Stretch`**（方便普通播放器倍速听歌/播客而无需重开设备）、分析抽头 |
| **`LOW_LATENCY`** | WASAPI `IAudioClient3::InitializeSharedAudioStream` 最小周期（不支持时按 `allow_exclusive_fallback` 试独占事件模式，否则回退最小缓冲并如实报告）；AAudio `LOW_LATENCY`；Core Audio 最小安全缓冲（128–256 帧） | 优先采用设备原生采样率以消除重采样延迟；查询 `LnvAudioChainInfo` 可得实际周期帧数与硬件报告延迟 | `device_id` 不存在 → `LNV_ERR_NOT_FOUND`；OS/驱动失败 → `LNV_ERR_IO`；明确不支持低延迟且不允许回退 → `LNV_ERR_UNSUPPORTED` | 允许实时安全多流混音、EQ 与轻量 DSP；**禁止挂载高延迟 `Signalsmith Stretch`**（返回 `LNV_ERR_PRECONDITION`） |
| **`CREATIVE`** | **允许使用与 `LOW_LATENCY` 相同的低延迟设备配置**（WASAPI `IAudioClient3` / Core Audio 小周期 / AAudio `LOW_LATENCY`，支持 `desired_period_frames` 提示），同时允许挂接高延迟 DSP（这是与 `STANDARD` 的核心区别：`STANDARD` 始终走普通共享默认缓冲，适合常规播放；`CREATIVE` 面向编曲/DJ/互动音频场景，将低延迟设备响应与完整 Stretch/多总线结合） | 内部统一 `F32` 混音，支持任意源采样率经 §3.4 高质量重采样器转换 | `device_id` 不存在 → `LNV_ERR_NOT_FOUND`；OS/驱动失败 → `LNV_ERR_IO` | 开放全部能力：多总线、10 段/参数 EQ、前视限幅器、**低延迟设备下同时启用 `Signalsmith Stretch`**（`0.5×–2.0×` 变速、`±12` 半音变调）、分析抽头 |

- **`BITPERFECT` 下只读 `LnvAudioTap` 的三条强制条件**（Claude 决定，2026-12-09）：
  1. 样本只读拷贝**必须发生在整数样本写入设备输出缓冲之后**；
  2. 整数到 `float32` 的转换**仅在 Tap 自己的 SPSC 环写入路径中进行**，绝不触碰或延迟送往 DAC 的整数样本；
  3. 挂接 Tap 后 `LnvAudioChainInfo::is_bitperfect` 保持 `true`，且 `BITPERFECT` 模式下 Tap **只能挂接在主总线上**（`desc->bus` 为 `{0}` 或 `master_bus`，否则返回 `LNV_ERR_PRECONDITION`）。

#### 3.3 信号链透明性报告与硬件音量（`02-audio.md` §3）

```c
typedef struct LnvAudioChainInfo {
    LnvAudioMode mode;
    LnvAudioSpec requested_spec;    /* format/rate/channels/valid_bits requested by caller or primary stream */
    LnvAudioSpec device_spec;       /* actual hardware/OS endpoint format/rate/channels/valid_bits */
    uint32_t     period_frames;     /* negotiated device callback period in frames */
    int64_t      device_latency_ns; /* reported hardware + driver latency */
    int64_t      dsp_latency_ns;    /* sum of active DSP inherent latencies (limiter + stretch) */
    bool         is_exclusive;      /* true if exclusive/hog mode acquired */
    bool         is_bitperfect;     /* true iff BITPERFECT + integer pass-through + zero DSP/resampling */
    bool         is_resampled;      /* true if source rate != device rate */
    bool         dsp_active;        /* true if any gain != 1.0, EQ, limiter, or stretch is active */
    bool         has_hardware_volume; /* true if endpoint exposes hardware volume control (for set_hardware_volume) */
    char         backend_name[32];  /* e.g. "wasapi", "coreaudio", "alsa", "pulseaudio", "aaudio", "offline" */
    char         summary[160];      /* human-readable chain summary for player UI */
} LnvAudioChainInfo;
```

- **硬件音量接口**：新增 `lnv_audio_output_set_hardware_volume(LnvAudioOutput *output, float volume)`（`volume` ∈ `[0.0f, 1.0f]`，传 NaN 或越界返回 `LNV_ERR_INVALID_ARGUMENT`）。仅在端点具备硬件音量控制（`has_hardware_volume == true`，例如 WASAPI `IAudioEndpointVolume` 硬件端点、Core Audio `kAudioHardwareServiceDeviceProperty_VirtualMainVolume`、ALSA 硬件混音控件）时设置并返回 `LNV_OK`，**绝不在软件中修改 PCM 样本**；端点无硬件音量或离线后端时返回 **`LNV_ERR_UNSUPPORTED`**。

#### 3.4 `STANDARD` / `CREATIVE` 高质量重采样器选型与质量目标

`miniaudio 0.11.26` 内置重采样器仅为线性插值，44.1 kHz → 48 kHz 转换的镜像混叠无法达到 Hi-Fi 播放器要求，因此 **`STANDARD`/`CREATIVE` 绝不使用 miniaudio 的线性重采样**。
- **质量目标**（44.1 kHz ↔ 48 kHz 与 96 kHz → 48 kHz）：
  - 通带纹波（Passband ripple）：`0` 至 `0.90 × Nyquist` 内 **≤ ±0.05 dB**；
  - 阻带衰减（Stopband attenuation）：**≥ 100 dB**；
  - 实时约束：`process()` 期间 **0 堆分配、0 锁**，仅在流创建/采样率变化时于非实时线程初始化。
- **选定方案与 ADR 约束**：选定 **`SpeexDSP` 重采样器**（仅取单文件 `resample.c` + `speex_resampler.h` 等最小集合，BSD-3-Clause，约 +11–16 KiB，质量档 8–10 上游给出的指标满足通带平坦与 > 100 dB 阻带衰减，待 `ADR-0016` 审定后回填实测值，`speex_resampler_process_interleaved_float` 零堆分配，且支持固定延迟查询纳入 `dsp_latency_ns`）；按 `AGENTS.md` §2 第 7 条，在 `T3-AUD-01` 正式入库前须经 **`ADR-0016`** 实测验证许可证、体积、通带/阻带实测曲线与零分配探针并获 Claude 批准（若 ADR 评审倾向零新增第三方依赖，则备选为在 `src/audio/` 自研 Kaiser 窗多相 sinc 重采样器并达同等指标）。

---

### 四、内容时钟 `LnvAudioPosition` 与变速历史环（`01-time-and-clocks.md`）

音频线程通过平台薄补丁（`ADR-0013` 条件 3）周期性读取硬件 `(host_h_ns, device_frame)` 观测对并推送到状态环；属主线程在 `lnv_audio_output_poll` 或查询位置时将其喂入 Core 的 `LnvClockMap`（`include/lunivect/core/time.h`，2 秒稳健回归 + ±0.5% 限速平滑，突变时重置并递增 `generation`）。

```c
typedef uint32_t LnvAudioStreamState;
#define LNV_AUDIO_STREAM_STOPPED  0u
#define LNV_AUDIO_STREAM_PLAYING  1u
#define LNV_AUDIO_STREAM_PAUSED   2u
#define LNV_AUDIO_STREAM_DRAINING 3u /* EOS marked; playing remaining buffered frames */
#define LNV_AUDIO_STREAM_ENDED    4u /* all buffered frames played out to DAC */

typedef struct LnvAudioPosition {
    int64_t             content_ns;         /* audible content position at `host_time_ns`, latency-compensated */
    int64_t             host_time_ns;       /* H-clock timestamp (lnv_time_now_ns) when evaluated */
    uint64_t            frames_played;      /* source frames rendered (excluding underrun silence) */
    uint32_t            generation;         /* increments on Seek, device switch/recreate, or clock discontinuity */
    float               playback_rate;      /* effective audible content-time rate (0.0 when paused/stopped) */
    int64_t             device_latency_ns;  /* hardware/driver output latency compensated */
    int64_t             dsp_latency_ns;     /* inherent DSP latency (resampler + limiter lookahead + stretch) */
    double              clock_residual_ns;  /* LnvClockMap fit residual (quality metric for diagnostics/benchmarks) */
    uint64_t            underrun_count;     /* cumulative underruns on this stream */
    LnvAudioStreamState state;
} LnvAudioPosition;

/**
 * Extrapolate audible content time at `target_h_ns` (e.g., predicted display `t_present`) from a
 * snapshot returned by `lnv_audio_stream_position`. Pure calculation; safe on any thread.
 * Formula: pos->content_ns + (int64_t)((double)(target_h_ns - pos->host_time_ns) * (double)pos->playback_rate)
 * @return Extrapolated content time in nanoseconds (clamped >= 0).
 * @ownership Pure value query.
 * @thread any-thread
 * @stability experimental
 */
LNV_INLINE int64_t lnv_audio_position_at(const LnvAudioPosition *pos, int64_t target_h_ns)
{
    if (!pos) return 0;
    if (pos->state != LNV_AUDIO_STREAM_PLAYING && pos->state != LNV_AUDIO_STREAM_DRAINING) {
        return pos->content_ns;
    }
    int64_t dt = target_h_ns - pos->host_time_ns;
    int64_t out = pos->content_ns + (int64_t)((double)dt * (double)pos->playback_rate);
    return out < 0 ? 0 : out;
}
```

#### 关键时钟规则（含高延迟下变速精确插值）
1. **变速历史环插值（解决蓝牙 ≥ 200 ms 高延迟下变速误差）**：
   - 耳朵在 `host_time_ns` 此刻听到的声音，是在 `device_latency + dsp_latency` 之前渲染的；若这期间播放速率从 `1.0×` 切换到 `2.0×`，直接用当前速率乘以延迟会产生上百毫秒误差，无法满足 `02-audio.md` §10 的 `< 10 ms` 目标。
   - **规范做法**：每条流在音频线程维护一条预分配的小型无锁历史环（至少 512 条记录，在 48 kHz / 256 帧周期下覆盖 ≥ 2.7 秒，远超最大蓝牙设备延迟 + Stretch/Limiter DSP 延迟）。音频线程在**每次回调**发布一条四元组：
     `(device_frame_start, source_content_ns, playback_rate, generation)`
     其中 `source_content_ns` 为本次回调首帧对应的**经 Stretch `inputLatency() + outputLatency()` 与限幅器/重采样器固有延迟折算后**的源内容时间戳，`playback_rate` 为该次回调实际生效的内容速率（暂停/欠载时为 `0.0`）。
   - 属主线程计算 `lnv_audio_stream_position` 时：
     1. 用 `LnvClockMap` 把 `now_h_ns` 映射为设备此刻已渲染帧号，减去设备硬件延迟帧数，得到此刻**真正可听见的设备帧** `audible_device_frame`；
     2. 在该流的历史环中定位包含 `audible_device_frame` 的相邻条目 `e_k`（`e_k.device_frame_start <= audible_device_frame < e_{k+1}.device_frame_start`）；
     3. 用该历史时刻的速率精确插值：`content_ns = e_k.source_content_ns + (int64_t)((double)(audible_device_frame - e_k.device_frame_start) / device_sample_rate * 1e9 * (double)e_k.playback_rate)`，并将 `out_pos->playback_rate` 设为 `e_k.playback_rate`。
   - 从而保证即使在 200 ms 蓝牙延迟下于 `0.5×–2.0×` 之间任意切换速率，`content_ns` 与实际听感输出误差始终 `< 10 ms`。
   - **暂停与结束（T5-OPUS-A）**：`PAUSED` 与 `ENDED` 状态下同样按历史环推算，因为设备还要继续播出暂停前已渲染的声音；到达暂停点后停住，恢复后要等新的声音真正可听见才继续。暂停期间 DSP 不运行，历史条目写入的是“已离开 DSP 的内容时间”，不是已从环中取走的内容时间。同一 `generation` 内 `content_ns` 不倒退：DSP 延迟变大时时钟停下来等声音追上。
2. **`generation` 语义**：发生以下任一事件时 `generation` 严格递增：
   - 调用 `lnv_audio_stream_seek_reset(output, stream, new_content_ns)`；
   - 输出设备热切换或重建；
   - `LnvClockMap` 检测到超过平滑阈值的硬件时钟跳变或严重欠载不连续。
   应用可将 `(content_ns, generation)` 直接传入 `LnvAnimDriver` 的 `LNV_ANIM_CLOCK_CONTENT` 槽位实现音画与界面动画同步。
3. **设备热切换连续性**：在 `STANDARD` 模式下系统默认设备变更或拔插重连时，在非实时线程重建底层 `ma_device` 并保留各流已播放位置，使 `content_ns` 连续且 `generation` 递增。

---

### 五、完整 C API 声明草案（`include/lunivect/audio.h`）

#### 5.1 引擎与设备枚举

```c
typedef uint32_t LnvAudioEngineFlags;
#define LNV_AUDIO_ENGINE_OFFLINE 0x1u /* deterministic software-only engine (no OS audio device; for CI/tests/bench) */

typedef struct LnvAudioEngineDesc {
    uint32_t            size;
    LnvAudioEngineFlags flags;
} LnvAudioEngineDesc;

typedef struct LnvAudioDeviceInfo {
    char     id[256];               /* opaque stable UTF-8 device ID for LnvAudioOutputDesc::device_id */
    char     name[256];             /* human-readable UTF-8 device name */
    bool     is_default;
    uint32_t native_sample_rate;    /* 0 if unknown */
    uint32_t native_channels;       /* 0 if unknown */
} LnvAudioDeviceInfo;

LNV_API LnvResult lnv_audio_engine_create(LnvContext *ctx, const LnvAudioEngineDesc *desc, LnvAudioEngine **out_engine);
LNV_API void      lnv_audio_engine_destroy(LnvAudioEngine *engine);
LNV_API LnvResult lnv_audio_engine_list_devices(LnvAudioEngine *engine, LnvAudioDeviceInfo *out_devices,
                                                uint32_t max, uint32_t *out_count);
LNV_API LnvResult lnv_audio_engine_probe_format(LnvAudioEngine *engine, const char *device_id,
                                                LnvAudioMode mode, LnvAudioSpec spec);
```

- **超长设备 ID 规则**：`LnvAudioDeviceInfo::id` 容量为 **256 字节**（含 NUL 终止符）。若底层 OS 返回的设备标识 UTF-8 长度超过 255 字节，**绝不截断**（防止两个不同设备被截断成相同 ID 造成碰撞），而是跳过该设备不列入 `out_devices`，并在 `[owner-thread]` 通过 `lnv_log_warn` 记一条结构化诊断日志。

#### 5.2 输出设备打开、硬件音量、热插拔策略、轮询与离线渲染

```c
typedef uint32_t LnvAudioDisconnectPolicy;
#define LNV_AUDIO_ON_DISCONNECT_PAUSE             0u /* music player default: pause streams, keep content clock */
#define LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT 1u /* game default: reopen default device and continue (BITPERFECT falls back to PAUSE+DISCONNECTED if new default mismatches) */

typedef uint32_t LnvAudioEventKind;
#define LNV_AUDIO_EVENT_DEVICE_SWITCHED     1u
#define LNV_AUDIO_EVENT_DEVICE_DISCONNECTED 2u
#define LNV_AUDIO_EVENT_UNDERRUN            3u
#define LNV_AUDIO_EVENT_STREAM_ENDED        4u

typedef struct LnvAudioEvent {
    LnvAudioEventKind kind;
    LnvAudioStream    stream; /* {0} for output-wide events */
    uint64_t          value;  /* underrun count or reason code */
} LnvAudioEvent;

typedef void (*LnvAudioEventFn)(LnvAudioOutput *output, const LnvAudioEvent *event, void *user);

typedef struct LnvAudioOutputDesc {
    uint32_t                 size;
    LnvAudioMode             mode;
    const char              *device_id;                /* NULL = system default playback device */
    LnvAudioSpec             spec;                     /* required for BITPERFECT; 0 fields = device native for others */
    uint32_t                 desired_period_frames;    /* 0 = backend default (hint for LOW_LATENCY / CREATIVE / offline) */
    bool                     follow_default_device;    /* STANDARD only (default true when device_id == NULL) */
    bool                     allow_exclusive_fallback; /* LOW_LATENCY / CREATIVE only: allow exclusive event if IAudioClient3 absent */
    LnvAudioDisconnectPolicy disconnect_policy;
    LnvAudioEventFn          on_event;                 /* invoked ONLY inside lnv_audio_output_poll on owner-thread */
    void                    *user;
} LnvAudioOutputDesc;

LNV_API LnvResult   lnv_audio_output_open(LnvAudioEngine *engine, const LnvAudioOutputDesc *desc, LnvAudioOutput **out_output);
LNV_API void        lnv_audio_output_close(LnvAudioOutput *output);
LNV_API LnvResult   lnv_audio_output_poll(LnvAudioOutput *output);
LNV_API LnvResult   lnv_audio_output_chain_info(const LnvAudioOutput *output, LnvAudioChainInfo *out_info);
LNV_API LnvAudioBus lnv_audio_output_master_bus(const LnvAudioOutput *output);
LNV_API LnvResult   lnv_audio_output_set_hardware_volume(LnvAudioOutput *output, float volume);
LNV_API LnvResult   lnv_audio_output_render_offline(LnvAudioOutput *output, void *out_pcm, uint32_t frame_count);
```

#### 5.3 音频流（推环模式、无缝播放，与 Media 解耦）

```c
typedef struct LnvAudioStreamDesc {
    uint32_t     size;
    LnvAudioSpec source_spec;          /* PCM format/rate/channels/valid_bits fed via write_pcm */
    LnvAudioBus  bus;                  /* {0} = master bus */
    uint32_t     ring_capacity_frames; /* 0 = mode default (200 ms STANDARD/CREATIVE, 40 ms LOW_LATENCY) */
    float        initial_gain;         /* linear gain; must be 1.0f in BITPERFECT */
    float        initial_pan;          /* [-1.0, 1.0]; must be 0.0f in BITPERFECT */
} LnvAudioStreamDesc;

LNV_API LnvResult lnv_audio_stream_create(LnvAudioOutput *output, const LnvAudioStreamDesc *desc, LnvAudioStream *out_stream);
LNV_API void      lnv_audio_stream_destroy(LnvAudioOutput *output, LnvAudioStream stream);

LNV_API LnvResult lnv_audio_stream_play(LnvAudioOutput *output, LnvAudioStream stream);
LNV_API LnvResult lnv_audio_stream_pause(LnvAudioOutput *output, LnvAudioStream stream);
LNV_API LnvResult lnv_audio_stream_stop(LnvAudioOutput *output, LnvAudioStream stream);
LNV_API LnvResult lnv_audio_stream_seek_reset(LnvAudioOutput *output, LnvAudioStream stream, int64_t content_ns);

LNV_API LnvResult lnv_audio_stream_set_gain(LnvAudioOutput *output, LnvAudioStream stream, float linear_gain);
LNV_API LnvResult lnv_audio_stream_set_pan(LnvAudioOutput *output, LnvAudioStream stream, float pan);
LNV_API LnvResult lnv_audio_stream_set_muted(LnvAudioOutput *output, LnvAudioStream stream, bool muted);
LNV_API LnvResult lnv_audio_stream_position(const LnvAudioOutput *output, LnvAudioStream stream, LnvAudioPosition *out_pos);

LNV_API uint32_t  lnv_audio_stream_writable_frames(const LnvAudioOutput *output, LnvAudioStream stream);
LNV_API LnvResult lnv_audio_stream_write_pcm(LnvAudioOutput *output, LnvAudioStream stream,
                                             const void *pcm, uint32_t frame_count, uint32_t *out_written);
LNV_API LnvResult lnv_audio_stream_mark_eos(LnvAudioOutput *output, LnvAudioStream stream);
```

- **无缝播放（Gapless Playback）官方做法**：
  - **同格式连续曲目**（适用于所有四种模式，包括 `BITPERFECT`）：前一首解码至末尾时**不调用 `lnv_audio_stream_mark_eos`**，直接把下一首（相同 `source_spec`）的 PCM 帧连续写入同一条 `LnvAudioStream` 的 SPSC 环；应用记录曲目拼接点累计推入的源帧数 `boundary_frame`（对应源内容时刻 `boundary_ns = boundary_frame * 1e9 / sample_rate`），当 `lnv_audio_stream_position` 报告的延迟补偿后 `content_ns >= boundary_ns` 时切换 UI 曲目信息，全程输出逐样本连续、零静音缝隙。
  - **曲尾收尾（T5-OPUS-A）**：流在 `mark_eos` 处的最后一帧取走之后，混音器继续向该流的重采样器、Stretch 与限幅器送入静音，直到它们把存着的声音全部放出，才进入 `ENDED`。收尾期间内容时间照常前进，但不超过曲目长度。
  - **跨格式连续曲目**：
    - `STANDARD` / `CREATIVE` / `LOW_LATENCY`：可由 Media 侧统一重采样到流的 `source_spec` 后继续写入同一条流，或预建第二条流衔接；
    - `BITPERFECT`：不同采样率/位深/声道必须关闭并重开 `LnvAudioOutput` 协商硬件格式，**不支持跨格式无缝播放**。

#### 5.4 混音总线、DSP 节点与只读分析抽头

```c
/* Buses (forbidden in BITPERFECT -> LNV_ERR_PRECONDITION) */
typedef struct LnvAudioBusDesc {
    uint32_t    size;
    LnvAudioBus parent;       /* {0} = master bus */
    float       initial_gain; /* linear, default 1.0 */
} LnvAudioBusDesc;

LNV_API LnvResult lnv_audio_bus_create(LnvAudioOutput *output, const LnvAudioBusDesc *desc, LnvAudioBus *out_bus);
LNV_API void      lnv_audio_bus_destroy(LnvAudioOutput *output, LnvAudioBus bus);
LNV_API LnvResult lnv_audio_bus_set_gain(LnvAudioOutput *output, LnvAudioBus bus, float linear_gain);
LNV_API LnvResult lnv_audio_bus_set_muted(LnvAudioOutput *output, LnvAudioBus bus, bool muted);

/* DSP nodes attached to a stream or bus (forbidden in BITPERFECT -> LNV_ERR_PRECONDITION) */
typedef uint32_t LnvAudioDspKind;
#define LNV_AUDIO_DSP_EQ      1u /* cascaded biquad parametric / 10-band graphic EQ */
#define LNV_AUDIO_DSP_LIMITER 2u /* lookahead brickwall limiter (anti-clipping after EQ boost) */
#define LNV_AUDIO_DSP_STRETCH 3u /* Signalsmith Stretch: tempo 0.5..2.0x, pitch -12..+12 st (STANDARD & CREATIVE) */

typedef uint32_t LnvAudioEqBandType;
#define LNV_AUDIO_EQ_PEAK       0u
#define LNV_AUDIO_EQ_LOW_SHELF  1u
#define LNV_AUDIO_EQ_HIGH_SHELF 2u
#define LNV_AUDIO_EQ_LOW_PASS   3u
#define LNV_AUDIO_EQ_HIGH_PASS  4u

typedef struct LnvAudioEqBand {
    LnvAudioEqBandType type;
    float              frequency_hz;
    float              gain_db; /* [-24.0, +24.0] */
    float              q;       /* > 0.0 */
    bool               enabled;
} LnvAudioEqBand;

typedef struct LnvAudioLimiterParams {
    float ceiling_db;   /* e.g. -0.3 dBFS */
    float lookahead_ms; /* e.g. 5.0 ms (contributes to dsp_latency_ns) */
    float release_ms;   /* e.g. 50.0 ms */
} LnvAudioLimiterParams;

typedef struct LnvAudioStretchParams {
    float tempo;           /* [0.5f, 2.0f]; 1.0f = normal speed */
    float pitch_semitones; /* [-12.0f, +12.0f]; 0.0f = normal pitch */
    bool  cheaper_mode;    /* true -> presetCheaper(), false -> presetDefault() */
} LnvAudioStretchParams;

typedef struct LnvAudioDspDesc {
    uint32_t        size;
    LnvAudioDspKind kind;
    LnvAudioStream  stream;        /* attach to stream XOR bus; exactly one must be non-null */
    LnvAudioBus     bus;
    uint32_t        eq_band_count; /* EQ only, 1..LNV_AUDIO_MAX_EQ_BANDS */
    bool            bypass;
} LnvAudioDspDesc;

LNV_API LnvResult lnv_audio_dsp_create(LnvAudioOutput *output, const LnvAudioDspDesc *desc, LnvAudioDsp *out_dsp);
LNV_API void      lnv_audio_dsp_destroy(LnvAudioOutput *output, LnvAudioDsp dsp);
LNV_API LnvResult lnv_audio_dsp_set_bypass(LnvAudioOutput *output, LnvAudioDsp dsp, bool bypass);
LNV_API LnvResult lnv_audio_dsp_set_eq_bands(LnvAudioOutput *output, LnvAudioDsp dsp,
                                             const LnvAudioEqBand *bands, uint32_t count);
LNV_API LnvResult lnv_audio_dsp_set_limiter(LnvAudioOutput *output, LnvAudioDsp dsp, const LnvAudioLimiterParams *params);
LNV_API LnvResult lnv_audio_dsp_set_stretch(LnvAudioOutput *output, LnvAudioDsp dsp, const LnvAudioStretchParams *params);

/* Read-only analysis tap: allowed in all modes (in BITPERFECT: master bus only, copied after integer
 * device buffer write, float conversion happens only in tap's ring, is_bitperfect stays true). */
typedef uint32_t LnvAudioFftWindow;
#define LNV_AUDIO_WINDOW_HANN            0u
#define LNV_AUDIO_WINDOW_BLACKMAN_HARRIS 1u

typedef struct LnvAudioTapDesc {
    uint32_t          size;
    LnvAudioBus       bus;         /* {0} = master bus (required in BITPERFECT) */
    uint32_t          fft_size;    /* power of 2 in [512, 16384]; 0 = metering only (no FFT) */
    LnvAudioFftWindow window;
    bool              a_weighting;
    float             smoothing;   /* [0.0, 0.99] exponential time smoothing */
} LnvAudioTapDesc;

typedef struct LnvAudioMeter {
    float    peak_db[LNV_AUDIO_MAX_CHANNELS];
    float    rms_db[LNV_AUDIO_MAX_CHANNELS];
    uint32_t channels;
    uint64_t dropped_frames;
} LnvAudioMeter;

LNV_API LnvResult lnv_audio_tap_create(LnvAudioOutput *output, const LnvAudioTapDesc *desc, LnvAudioTap *out_tap);
LNV_API void      lnv_audio_tap_destroy(LnvAudioOutput *output, LnvAudioTap tap);
LNV_API LnvResult lnv_audio_tap_read_meter(LnvAudioOutput *output, LnvAudioTap tap, LnvAudioMeter *out_meter);
LNV_API LnvResult lnv_audio_tap_read_spectrum(LnvAudioOutput *output, LnvAudioTap tap,
                                              float *out_bins_db, uint32_t bin_count, uint32_t *out_written);
```

#### 5.5 非实时音频分析辅助（波形金字塔与自研 BPM）

> 2026-12-26：BPM 检测（`LnvAudioBpmResult`、`lnv_audio_bpm_detect`）已删掉，见 `docs/decisions/2026-12-26-remove-bpm-and-code-buffer.md`。

```c
typedef struct LnvAudioPeak {
    float min_sample;
    float max_sample;
} LnvAudioPeak;

typedef struct LnvAudioWaveformDesc {
    uint32_t size;
    uint32_t base_samples_per_bucket; /* default 256; power of 2 in [64, 4096] */
    uint32_t max_levels;              /* pyramid levels, default 8 */
} LnvAudioWaveformDesc;

typedef struct LnvAudioWaveform        LnvAudioWaveform;        /* immutable peak pyramid; owned by caller */
typedef struct LnvAudioWaveformBuilder LnvAudioWaveformBuilder; /* incremental streaming builder; single-caller */

LNV_API LnvResult lnv_audio_waveform_builder_create(LnvContext *ctx, const LnvAudioWaveformDesc *desc,
                                                    uint32_t channels, LnvAudioWaveformBuilder **out_builder);
LNV_API LnvResult lnv_audio_waveform_builder_push_f32(LnvAudioWaveformBuilder *b, const float *interleaved_pcm,
                                                      uint32_t frame_count);
LNV_API LnvResult lnv_audio_waveform_builder_finish(LnvAudioWaveformBuilder *b, LnvAudioWaveform **out_waveform);
LNV_API void      lnv_audio_waveform_builder_destroy(LnvAudioWaveformBuilder *b);

LNV_API void      lnv_audio_waveform_destroy(LnvAudioWaveform *wf);
LNV_API uint32_t  lnv_audio_waveform_level_count(const LnvAudioWaveform *wf);
LNV_API uint32_t  lnv_audio_waveform_level_peaks(const LnvAudioWaveform *wf, uint32_t level,
                                                 const LnvAudioPeak **out_peaks); /* borrowed until wf destroyed */

typedef struct LnvAudioBpmResult {
    float bpm;        /* detected tempo (e.g. 60.0..200.0); 0 if undetermined */
    float phase_sec;  /* estimated first beat offset in seconds */
    float confidence; /* [0.0, 1.0] */
} LnvAudioBpmResult;

LNV_API LnvResult lnv_audio_bpm_detect(LnvContext *ctx, const float *interleaved_pcm, uint32_t frame_count,
                                       uint32_t sample_rate, uint32_t channels, LnvAudioBpmResult *out_result);
```

#### 5.6 全部公共函数的 `@thread` / `@ownership` / `@return` 规范汇总表（`01-c-api-conventions.md` §2.4）

实现 `include/lunivect/audio.h` 时，每个公共函数头注释必须逐项包含下表契约：

| 函数 | `@thread` | `@ownership` | `@return` |
|---|---|---|---|
| `lnv_audio_engine_create` | `owner-thread` | 调用方拥有 `*out_engine`（`destroy` 释放）；借用 `ctx`（须长于引擎存活） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `OUT_OF_MEMORY` / `IO` |
| `lnv_audio_engine_destroy` | `owner-thread` | 释放 `engine`（接受 NULL）；调用前须先关闭全部 `LnvAudioOutput` | `void` |
| `lnv_audio_engine_list_devices` | `owner-thread` | 写入调用方缓冲 `out_devices[0..max)`；跳过超长 ID（>255 B）并记警告 | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `IO` |
| `lnv_audio_engine_probe_format` | `owner-thread` | 纯查询（可在 `engine` 内缓存探测结果） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `NOT_FOUND` / `BUSY` / `UNSUPPORTED` / `IO` |
| `lnv_audio_output_open` | `owner-thread` | 调用方拥有 `*out_output`（`close` 释放）；拷贝 `desc->device_id` | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `NOT_FOUND` / `BUSY` / `UNSUPPORTED` / `OUT_OF_MEMORY` / `IO` |
| `lnv_audio_output_close` | `owner-thread` | 停止设备并释放 `output` 及其下全部句柄（接受 NULL）；前提：全部流 feeder 已停止调用 | `void` |
| `lnv_audio_output_poll` | `owner-thread` | 排空状态/时钟环、回收安全 epoch、处理热插拔重建并派发 `on_event`（非阻塞） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `OUT_OF_MEMORY` / `IO` |
| `lnv_audio_output_chain_info` | `owner-thread` | 写入调用方 `*out_info` | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` |
| `lnv_audio_output_master_bus` | `owner-thread` | 返回只读句柄（随 `output` 存活，不可销毁） | `LnvAudioBus`（非法 `output` 返回 `{0}`） |
| `lnv_audio_output_set_hardware_volume` | `owner-thread` | 纯参数下发，仅调硬件端点音量不改软件 PCM | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `UNSUPPORTED` / `IO` |
| `lnv_audio_output_render_offline` | `owner-thread` | 写入调用方 `out_pcm`（仅 `LNV_AUDIO_ENGINE_OFFLINE`） | `OK` / `PRECONDITION` / `INVALID_ARGUMENT` / `WRONG_THREAD` |
| `lnv_audio_stream_create` | `owner-thread` | 由 `output` 管理槽位，调用方配对调用 `destroy` | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `PRECONDITION` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` |
| `lnv_audio_stream_destroy` | `owner-thread` | 立即失效句柄并挂入 epoch 延迟回收（接受 `{0}`）；前提：该流 feeder 已停止调用 | `void` |
| `lnv_audio_stream_play` / `pause` / `stop` | `owner-thread` | 投递命令环（非阻塞） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `STALE_HANDLE` / `BUSY` |
| `lnv_audio_stream_seek_reset` | `owner-thread` | 锁存写游标并投递 `SEEK_FLUSH`，递增 `generation`；调用前 feeder 须暂停旧位置写入；从调用起，正在收尾或已结束的流就以目标位置报告 `PLAYING` | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `STALE_HANDLE` / `BUSY` |
| `lnv_audio_stream_set_gain` / `set_pan` / `set_muted` | `owner-thread` | 投递参数平滑目标（`BITPERFECT` 下 gain≠1 / pan≠0 拒收） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `STALE_HANDLE` / `PRECONDITION` / `BUSY` |
| `lnv_audio_stream_position` | `owner-thread` | 写入调用方 `*out_pos`（经时钟历史环插值） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `STALE_HANDLE` |
| `lnv_audio_stream_writable_frames` | `feeder-thread`（单写者） | 无锁查询固定槽位流环剩余可写帧数 | `uint32_t`（非法或过期句柄返回 0） |
| `lnv_audio_stream_write_pcm` | `feeder-thread`（单写者） | 借用 `pcm` 拷贝入 SPSC 环，不阻塞；写入实际帧数至 `*out_written` | `OK` / `INVALID_ARGUMENT` / `STALE_HANDLE` / `PRECONDITION`（并发多写者/已 `mark_eos`） |
| `lnv_audio_stream_mark_eos` | `feeder-thread`（单写者） | 原子置 EOS 标记，驱动 `PLAYING -> DRAINING -> ENDED` | `OK` / `INVALID_ARGUMENT` / `STALE_HANDLE` / `PRECONDITION` |
| `lnv_audio_bus_create` | `owner-thread` | 由 `output` 管理（`BITPERFECT` 禁止） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `PRECONDITION` / `STALE_HANDLE` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` |
| `lnv_audio_bus_destroy` | `owner-thread` | 立即失效句柄并延迟回收（不可销毁主总线；接受 `{0}`） | `void` |
| `lnv_audio_bus_set_gain` / `set_muted` | `owner-thread` | 投递参数平滑目标 | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `STALE_HANDLE` / `PRECONDITION` / `BUSY` |
| `lnv_audio_dsp_create` | `owner-thread` | 挂接至单流或单总线（`BITPERFECT` 禁止；`STRETCH` 仅 `STANDARD`/`CREATIVE`） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `PRECONDITION` / `STALE_HANDLE` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` |
| `lnv_audio_dsp_destroy` | `owner-thread` | 立即失效句柄并延迟回收（接受 `{0}`） | `void` |
| `lnv_audio_dsp_set_bypass` / `set_eq_bands` / `set_limiter` / `set_stretch` | `owner-thread` | 拷贝参数并经命令环或新快照下发（`set_stretch` 预配置可捕 `std::bad_alloc`） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `STALE_HANDLE` / `PRECONDITION` / `OUT_OF_MEMORY` / `BUSY` |
| `lnv_audio_tap_create` | `owner-thread` | 由 `output` 管理（`BITPERFECT` 下仅允许主总线） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `PRECONDITION` / `STALE_HANDLE` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` |
| `lnv_audio_tap_destroy` | `owner-thread` | 立即失效句柄并延迟回收（接受 `{0}`） | `void` |
| `lnv_audio_tap_read_meter` | `owner-thread` | 写入调用方 `*out_meter`（非阻塞） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `STALE_HANDLE` |
| `lnv_audio_tap_read_spectrum` | `owner-thread` | 从 Tap 环拉取样本并调用 KISS FFT 写入调用方 `out_bins_db` | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `STALE_HANDLE` / `PRECONDITION`（`fft_size == 0`） |
| `lnv_audio_waveform_builder_create` | `any-thread`（`ctx` 分配器线程安全） | 调用方拥有 `*out_builder`；记录 `ctx` 分配器指针（`ctx` 须长于 builder 与产出 `waveform` 存活） | `OK` / `INVALID_ARGUMENT` / `OUT_OF_MEMORY` |
| `lnv_audio_waveform_builder_push_f32` | `any-thread`（单实例非并发） | 借用 `interleaved_pcm`，增量累计峰值桶 | `OK` / `INVALID_ARGUMENT` / `OUT_OF_MEMORY` |
| `lnv_audio_waveform_builder_finish` | `any-thread`（单实例非并发） | 构造不可变 `*out_waveform` 归调用方所有（调用后 `b` 仍需 `builder_destroy`） | `OK` / `INVALID_ARGUMENT` / `OUT_OF_MEMORY` |
| `lnv_audio_waveform_builder_destroy` | `any-thread`（单实例非并发） | 释放 `b`（接受 NULL） | `void` |
| `lnv_audio_waveform_destroy` | `any-thread`（无其他读者时） | 释放 `wf`（接受 NULL） | `void` |
| `lnv_audio_waveform_level_count` / `level_peaks` | `any-thread`（只读并发安全） | 返回借用只读指针，有效至 `lnv_audio_waveform_destroy(wf)` | `uint32_t`（非法参数或越界 `level` 返回 0 并置 `*out_peaks = NULL`） |
| `lnv_audio_bpm_detect` | `any-thread`（`ctx` 分配器线程安全） | 借用 `interleaved_pcm`，临时缓冲随函数返回全部释放，写入 `*out_result` | `OK` / `INVALID_ARGUMENT` / `OUT_OF_MEMORY` |
| `lnv_audio_position_at` | `any-thread` | 纯值外推计算 | `int64_t`（钳位 `>= 0`） |

---

## 兼容性

- **全新可选模块**：`LNV_ENABLE_AUDIO`（默认 OFF，待 Phase 3 按需开启；关闭时对现有 Core/GPU/Platform/Render2D/Text/UI/App 零影响、零链接）；
- **Core 与 `07-memory-and-lifetime.md`**：直接复用 Phase 1 已入库的 `LnvClockMap`（零 Core ABI 变动）；本 PR 同步在 `docs/architecture/07-memory-and-lifetime.md` §1 将 `0x60–0x6F` 划为 Audio `0x60–0x67` / Media `0x68–0x6F`。

---

## 备选方案

1. **流数据源采用"音频回调内直接拉取回调（pull callback）"vs"非实时推入 SPSC 环（push ring）"**：
   - 若把解码/拉取回调暴露给用户并在 `[audio-thread]` 上执行，极易被用户代码引入文件 IO、锁或堆分配，直接破坏实时安全；
   - 采用每流 SPSC PCM 环（`lnv_audio_stream_write_pcm`）将解码与实时音频彻底隔离在不同线程，Audio 内部也无需暴露不可控的实时用户回调。
2. **`BITPERFECT` 下是否允许 `volume == 1.0` 走浮点混音再转回整数**：
   - 依 `02-audio.md` §3 规范：float32 无法精确表示 32-bit 整数 PCM，因此本 RFC 强制 `BITPERFECT` 走整数直通环（macOS HAL 客户端 IO 例外，仅放行经数学保证无损往返的 `≤ 24` 位整数并拒绝满 32 位 `S32`）。

---

## 测试计划（在 `T3-AUD-01` / `T3-AUD-02` / `T3-VAL-01` 执行）

1. **实时零分配与零锁探针（CI 强制）**：在离线引擎 `LNV_AUDIO_ENGINE_OFFLINE` 下，测试程序替换全局 C++ `operator new`/`delete`、钩住 `malloc`/`realloc`/`calloc`/`free` 并接入 `LnvAllocator` 计数与锁探针，在开启 10 段 EQ + 前视限幅 + `Signalsmith Stretch` + 频谱抽头的状态下连续运行 1,000 次 `lnv_audio_output_render_offline`（每块 256 帧），断言 **0 分配、0 锁、0 日志**；另注入 `configure()` 内存不足验证捕获 `std::bad_alloc` 并返回 `LNV_ERR_OUT_OF_MEMORY`。
2. **`BITPERFECT` 严格直通校验单元测试（`ADR-0013` 条件 2）**：
   - 构造假设备描述验证 `internalFormat` / 声道 / 采样率 / 转换器非直通任一项不匹配均返回 `LNV_ERR_UNSUPPORTED`；
   - 验证 Android `BITPERFECT` 返回 `LNV_ERR_UNSUPPORTED`、macOS 满 32 位 `S32` 返回 `LNV_ERR_UNSUPPORTED`、Linux 非 `hw:` 返回 `LNV_ERR_UNSUPPORTED`、`source_spec` 不匹配返回 `LNV_ERR_INVALID_ARGUMENT`、`SWITCH_TO_DEFAULT` 新设备不匹配时暂停并派发 `DEVICE_DISCONNECTED`；
   - 离线验证 `S16` / `S24_PACKED` / `S32`（含 `valid_bits=24`）输入经 `BITPERFECT` 输出逐样本一致（以及允许的零填充容器加宽）；尝试挂接 DSP、设 `gain != 1.0` 或把 Tap 挂到非主总线返回 `LNV_ERR_PRECONDITION`；验证主总线只读 Tap 下输出整数样本逐字节不变且 `is_bitperfect == true`；验证 `set_hardware_volume` 无硬件音量时返回 `LNV_ERR_UNSUPPORTED`。
3. **内容时钟、无竞态 `seek_reset` 与无缝衔接单元测试**：
   - 模拟 ±100 ppm 漂移 + 1 ms 抖动、Seek、暂停/恢复、欠载、设备热切换，验证 `generation` 正确递增；
   - **高延迟变速测试**：在模拟 **200 ms（蓝牙量级）输出延迟**下将速率从 `1.0×` 切换为 `2.0×` 与 `0.5×`，通过历史环插值验证整个过渡期间 `LnvAudioPosition::content_ns` 与真实可听见源位置误差 `< 10 ms`；
   - **无竞态 Seek 测试**：调用 `lnv_audio_stream_seek_reset` 后在音频回调处理 `SEEK_FLUSH` 之前立刻向 PCM 环写入新位置音频帧，断言**新数据 0 帧丢失**且旧位置数据 0 帧播出（5 ms 内为旧的最后一个样本值淡出与新数据淡入之和）；
   - **同格式无缝衔接测试**：两段相位连续的正弦/斜坡 PCM 首尾相接推入同一条流（不调用 `mark_eos`），在离线引擎渲染并断言拼接边界处逐样本连续、0 静音样本、无跳变；
   - **TSan 并发安全测试**：属主线程反复增删其他流的同时 feeder 线程持续对存活流调用 `write_pcm`，在 Linux TSan 下零数据竞争。
4. **DSP、重采样与分析单测**：重采样器 44.1 → 48 kHz 通带纹波（≤ ±0.05 dB）与阻带衰减（≥ 100 dB）测量、EQ 扫频响应、限幅器防削波（峰值 ≤ `ceiling_db`）、`KISS FFT` 正弦波峰值 bin 与能量守恒、波形金字塔 min/max 与多级下采样精确一致、合成节拍音轨（90 / 120 / 140 BPM）检测误差 ≤ 1 BPM。
5. **基准 `B-AUDIO-DSP`**：离线 10 段 EQ + 变速变调 + FFT 回调 CPU 占比与实时零分配报告接入 `tools/bench/bench.py`。
6. **实机人工验收（负责人）**：硬件 `BITPERFECT` 回采、低延迟回环、变速变调主观盲听、USB/蓝牙热插拔。

---

## 已决定的原未决问题（2026-12-09，Claude，已同步记入 `DECISIONS.md`）

1. **`Signalsmith Stretch` 模式范围**：在 **`STANDARD` 与 `CREATIVE`** 下均允许，在 `BITPERFECT` 与 `LOW_LATENCY` 下返回 `LNV_ERR_PRECONDITION`；`CREATIVE` 与 `STANDARD` 的核心区别为 `CREATIVE` 支持低延迟设备配置同时挂接 Stretch（见 §3.2）。
2. **`BITPERFECT` 下只读 `LnvAudioTap`**：**允许**，强制满足三条条件——只读拷贝发生在整数样本写入设备缓冲之后、浮点转换仅在 Tap 自己的环内进行、`is_bitperfect` 保持 `true` 且 Tap 只能挂在主总线上。
3. **事件派发线程**：全部 `on_event` 回调**仅在属主线程 `lnv_audio_output_poll` 中派发**。
