# RFC-0012: Audio 模块公共 API（设备输出、四种播放模式、内容时钟与 DSP）

- 状态：Draft（2026-12-09，待 Claude 审定；获批前不修改公共头文件与实现代码）
- 作者：Neon
- 审查者：待 Claude 审定
- 关联任务 / ADR：`T3-RFC-01`、`T3-AUD-01`、`T3-AUD-02`、`T3-VAL-01`；`ADR-0013`（Accepted，miniaudio 低层设备层 `MA_NO_DECODING` + 薄平台补丁）、`ADR-0014`（Accepted，Signalsmith Stretch + KISS FFT）；`docs/multimedia/02-audio.md`、`docs/multimedia/01-time-and-clocks.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`

---

## 动机

`ADR-0013` 与 `ADR-0014` 已定下 Audio 模块的底层实现策略：
- **Audio 与 Media 彻底解耦**：Audio 仅编译 `miniaudio 0.11.26` 低层设备层（`MA_NO_DECODING`）+ 薄平台时钟/独占补丁 + `Signalsmith Stretch 1.4.0` + `KISS FFT 131.2.0` + 自研 C17 DSP/分析，**不包含任何音频文件解码器**；应用可直接喂入 PCM（或由 Media 解码线程持续推入 PCM 环）；
- 在 `T3-AUD-01` 与 `T3-AUD-02` 开工前，必须冻结 `include/lunivect/audio.h` 的公共 C17/C++17 API：
  1. 明确系统对象、生成式句柄（及 `07-memory-and-lifetime.md` 的标签分配）与线程归属；
  2. 将实时线程契约（禁止/允许项、三条无锁 SPSC 环、编译扁平混音图与 epoch 回收）规范化并可由 CI 探针自动验证；
  3. 明确四种互斥播放模式（`BITPERFECT`/`STANDARD`/`LOW_LATENCY`/`CREATIVE`）的格式协商、直通校验与错误码语义；
  4. 定义与 Core `LnvClockMap`、Animation `LNV_ANIM_CLOCK_CONTENT` 对接的内容时钟 `LnvAudioPosition`（`generation` + 设备/DSP 延迟补偿）；
  5. 定义混音总线、DSP（10 段/参数 EQ、前视限幅、独立变速变调）、分析抽头（频谱/电平）以及非实时波形金字塔与 BPM 检测接口。

全部新声明位于 `include/lunivect/audio.h`，标 `@stability experimental`，依赖 Core（不依赖 GPU / Platform / UI / Media）。

---

## 范围

| 部分 | 本 RFC | 延后 / 归属他处 |
|---|---|---|
| `LnvAudioEngine`、设备枚举、离线确定性渲染后端 | 完整定义 | — |
| `LnvAudioOutput`、4 种模式与 `BITPERFECT` 严格校验、断连/跟随默认策略、信号链透明报告 | 完整定义 | — |
| `LnvAudioStream`（PCM 推环 + 非实时拉取回调）、`LnvAudioPosition` 内容时钟 | 完整定义 | — |
| `LnvAudioBus`、`LnvAudioDsp`（增益/声像、EQ、前视限幅、Signalsmith Stretch 变速变调） | 完整定义 | — |
| `LnvAudioTap`（无锁频谱分析抽头、KISS FFT 频谱、Peak/RMS 电平） | 完整定义 | — |
| 非实时波形峰值金字塔与自研 BPM 检测 | 完整定义 | — |
| 文件容器解封装、WAV/FLAC/MP3/Opus/Vorbis/AAC/ALAC 解码、标签/封面元数据 | 不定义（归 Media） | `ADR-0015` / `RFC-0013` |
| 录音/采集输入、空间 3D HRTF 声场、MIDI / 合成器 | 不定义 | Phase 5+ |

---

## 详细设计

### 一、对象、句柄标签与线程模型

#### 1.1 系统对象与生成式句柄

```c
typedef struct LnvAudioEngine LnvAudioEngine; /* system object: Context-bound, device registry & worker pool */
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

- **句柄标签修订**：本 RFC 获批后同步更新 `docs/architecture/07-memory-and-lifetime.md` §1，将原先合并的 `Audio/Media 0x60–0x6F` 细分为 `Audio 0x60–0x67` 与 `Media 0x68–0x6F`（与 `RFC-0011` 拆分 `Render2D`/`UI` 相同做法）。
- **显式对象参数**：所有句柄操作函数均显式传入所属 `LnvAudioOutput *`（遵守 `ADR-0007` 零全局表规则），跨 `LnvAudioOutput` 传错句柄返回 `LNV_ERR_STALE_HANDLE`。
- **销毁顺序**：销毁 `LnvAudioOutput` 自动停止设备并回收其下全部未显式销毁的 Stream/Bus/DSP/Tap；销毁 `LnvAudioEngine` 前必须先销毁其创建的全部 `LnvAudioOutput`（否则 Debug 断言、Release 记错并清理）。

#### 1.2 线程归属规则（`08-threading.md`）

| 线程类别 | 允许调用的接口 | 约束 |
|---|---|---|
| **`[owner-thread]`**（Context 属主线程） | 全部创建/销毁、设备枚举、输出开关、流控制（play/pause/stop/seek）、图拓扑与 DSP 参数修改、`lnv_audio_output_poll`、`lnv_audio_stream_position`、`lnv_audio_tap_read_*` | Debug 构建做属主线程断言，违规返回 `LNV_ERR_WRONG_THREAD` |
| **`[feeder-thread]`**（每条流唯一写线程，可为解码线程或属主线程） | `lnv_audio_stream_write_pcm`、`lnv_audio_stream_writable_frames`、`lnv_audio_stream_mark_eos` | SPSC 严格单写者；并发多写者属未定义，Debug 检出并发写并返回 `LNV_ERR_PRECONDITION` |
| **`[any-thread]`** | 离线纯计算分析函数（`lnv_audio_waveform_*`、`lnv_audio_bpm_detect`、`lnv_audio_position_at`） | 无可变共享状态 |
| **`[audio-thread]`**（设备回调线程，系统实时优先级） | **不对外暴露任何公共回调注册接口**（全部由模块内部确定性扁平图执行） | 遵守 §二强制实时契约 |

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
  4. 有界确定性 DSP 计算（增益斜坡、双二阶级联 EQ、固定前视缓冲限幅器、预配置完成的 `Signalsmith Stretch::process()`）。

#### 2.2 三条无锁 SPSC 环

1. **命令环（Owner → Audio）**：固定 POD 槽位（默认 512 槽，不扩容）。承载单流控制（`PLAY`/`PAUSE`/`STOP`/`SEEK_FLUSH`）、标量参数平滑目标（音量/声像/静音、EQ 系数、变速/变调目标值）以及新编译混音图指针的切换请求。环满时（正常帧率下不会发生）返回 `LNV_ERR_BUSY` 由属主线程下帧重试，**永不阻塞音频线程**。
2. **状态/时钟/分析环（Audio → Owner/Worker）**：
   - **状态与硬件时钟快照**：每次设备回调结束前发布原子快照（已播放硬件帧计数、平台补丁读得的 `(host_h_ns, device_frame)` 硬件时间戳对、当前完成 `completed_epoch`、各流已播放帧数与欠载计数、主总线 Peak/RMS 电平）；
   - **分析抽头 PCM 环（每 `LnvAudioTap` 一条）**：默认 4096–32768 帧可配容量；音频回调将抽头处浮点样本无锁写入该环（**环满时直接丢弃新样本并递增 `dropped_frames`**，永不阻塞）；FFT 在工作线程或属主线程非实时执行。
3. **每流 PCM 数据环（Feeder → Audio）**：
   - 流创建时按 `ring_capacity_frames`（默认 200 ms，如 48 kHz 下 9,600 帧；`LOW_LATENCY` 下可低至 20–50 ms）一次性预分配；
   - `BITPERFECT` 模式下环内直接存放源整数 PCM 字节（`S16` / `S24_PACKED` / `S24_IN_32` / `S32`），零格式转换；其余模式存放交错 `F32`（或在非实时写入侧/读取前已转为 `F32`）；
   - **欠载行为**：环内可读帧不足时，音频回调补零静音（`BITPERFECT` 补整数 0），递增 `underrun_count` 并通过状态快照上报，绝不等待解码线程。

#### 2.3 扁平混音图与 Epoch 延迟回收

- 每当属主线程增删 Stream/Bus/DSP/Tap 或变更路由拓扑时，在非实时线程分配并编译一份**不可变扁平执行计划**（`LnvAudioGraphSnapshot`：拓扑排序后的固定数组，含已预分配好的中间混音 scratch 缓冲、预配置好的 `Signalsmith Stretch` 与 EQ 状态指针），赋予单调递增的 `graph_epoch`，经命令环发送给音频线程。
- 音频线程在回调入口以 `memory_order_acquire` 切换到最新已到达的快照，并在回调退出前以 `memory_order_release` 写入 `completed_epoch = current_snapshot->epoch`。
- 旧快照及已销毁的 Stream/Bus/DSP/Tap 底层状态挂入属主线程的延迟回收队列（标记 `retired_epoch`）；调用 `lnv_audio_output_poll(output)` 或关闭设备时，仅释放满足 `completed_epoch >= retired_epoch` 的条目，**全程音频线程零锁且严格防 UAF**。

---

### 三、格式定义与四种互斥播放模式

#### 3.1 样本格式与限制常量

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
#define LNV_AUDIO_FMT_S24_PACKED 2u /* signed 24-bit packed 3-byte integer PCM */
#define LNV_AUDIO_FMT_S24_IN_32  3u /* signed 24-bit integer in 32-bit container (MSB-aligned or LSB-aligned per spec: LSB-aligned sign-extended int32) */
#define LNV_AUDIO_FMT_S32        4u /* signed 32-bit integer PCM */
#define LNV_AUDIO_FMT_F32        5u /* IEEE 754 32-bit float [-1.0, 1.0] */

typedef uint32_t LnvAudioMode;
#define LNV_AUDIO_MODE_BITPERFECT  0u /* exclusive integer pass-through; NO resampling, NO DSP/gain/fade */
#define LNV_AUDIO_MODE_STANDARD    1u /* shared system mixer; resampling & full DSP allowed */
#define LNV_AUDIO_MODE_LOW_LATENCY 2u /* IAudioClient3 / exclusive event / AAudio low-latency; RT-safe DSP */
#define LNV_AUDIO_MODE_CREATIVE    3u /* full DSP + independent time-stretch/pitch-shift + multi-bus */
```

#### 3.2 四种模式的格式协商与严格错误码语义

| 模式 | 设备访问与后端配置 | 格式协商规则 | 失败 / 冲突行为 | 混音图与 DSP 约束 |
|---|---|---|---|---|
| **`BITPERFECT`** | WASAPI `AUDCLNT_SHAREMODE_EXCLUSIVE` + `noAutoConvertSRC`；Core Audio `kAudioDevicePropertyHogMode` + `kAudioDevicePropertyNominalSampleRate`；ALSA `hw:CARD=...,DEV=...`；AAudio `AAUDIO_SHARING_MODE_EXCLUSIVE` | 必须显式提供目标整数格式（`S16`/`S24_PACKED`/`S24_IN_32`/`S32`，传 `F32` 或 `UNKNOWN` 返回 `LNV_ERR_INVALID_ARGUMENT`）、声道数与采样率。初始化后**强制核对**（`ADR-0013` 条件 2）：`internalFormat`、`internalChannels`、`internalSampleRate` 与请求逐项一致且数据转换器为直通 | 独占被其他进程占用 → `LNV_ERR_BUSY`；设备不支持该整数格式/采样率、或 miniaudio 仍启用了内部转换器、或 macOS hog 失败 → **`LNV_ERR_UNSUPPORTED`**，并写入清晰诊断原因；**绝不静默降级**（应用可根据错误决定是否重新以 `STANDARD` 打开） | 仅允许 1 条流（第 2 条返回 `LNV_ERR_PRECONDITION`）；禁止任何 DSP、禁止创建子总线、禁止设置增益 ≠ 1.0 或声像 ≠ 0.0（返回 `LNV_ERR_PRECONDITION`）；暂停直接停止输出（无软件淡出） |
| **`STANDARD`** | 共享模式（WASAPI 共享 / Core Audio 共享 / PulseAudio-PipeWire / AAudio 共享）；默认 `follow_default_device = true` | `format = UNKNOWN` / `sample_rate = 0` 时采用系统混音原生格式（通常 `F32` / 48 kHz）；流的采样率与设备不同时由高质量重采样器自动转换 | 默认设备不可用时返回 `LNV_ERR_NOT_FOUND` / `LNV_ERR_IO` | 允许最多 64 条流、16 条总线、EQ/限幅/增益平滑（5 ms 斜坡，防拉链噪声）；不允许开启 `Signalsmith Stretch`（或允许但推荐在 `CREATIVE` 使用，见 §未决问题） |
| **`LOW_LATENCY`** | WASAPI `IAudioClient3::InitializeSharedAudioStream` 最小周期（驱动不支持时按 `allow_exclusive_fallback` 可试独占事件模式，否则回退标准最小缓冲并如实报告）；AAudio `LOW_LATENCY`；Core Audio 最小安全缓冲（128–256 帧） | 优先采用设备原生采样率以消除重采样延迟；查询 `LnvAudioChainInfo` 可得实际周期帧数与硬件报告延迟 | 设备无法打开返回 `LNV_ERR_IO` / `LNV_ERR_UNSUPPORTED` | 允许实时安全混音与轻量 DSP；禁止在 `LOW_LATENCY` 下挂载高延迟 `Signalsmith Stretch`（返回 `LNV_ERR_PRECONDITION`） |
| **`CREATIVE`** | 共享或低延迟设备（同 `STANDARD` 可选） | 内部统一 `F32` 混音，支持任意源采样率重采样 | 同 `STANDARD` | 开放全部能力：多总线、10 段/参数 EQ、前视限幅器、独立变速（`0.5×–2.0×`）变调（`±12` 半音）、分析抽头 |

#### 3.3 信号链透明性报告（`02-audio.md` §3）

```c
typedef struct LnvAudioSpec {
    LnvAudioFormat format;
    uint32_t sample_rate;
    uint32_t channels;
} LnvAudioSpec;

typedef struct LnvAudioChainInfo {
    LnvAudioMode mode;
    LnvAudioSpec requested_spec;    /* format/rate/channels requested by caller or primary stream */
    LnvAudioSpec device_spec;       /* actual hardware/OS endpoint format/rate/channels */
    uint32_t period_frames;         /* negotiated device callback period in frames */
    int64_t  device_latency_ns;     /* reported hardware + driver latency */
    int64_t  dsp_latency_ns;        /* sum of active DSP inherent latencies (limiter + stretch) */
    bool     is_exclusive;          /* true if exclusive/hog mode acquired */
    bool     is_bitperfect;         /* true iff BITPERFECT + integer pass-through + zero DSP/resampling */
    bool     is_resampled;          /* true if source rate != device rate */
    bool     dsp_active;            /* true if any gain != 1.0, EQ, limiter, or stretch is active */
    char     backend_name[32];      /* e.g. "wasapi", "coreaudio", "alsa", "pulseaudio", "aaudio", "offline" */
    char     summary[160];          /* human-readable chain summary for player UI */
} LnvAudioChainInfo;
```

---

### 四、内容时钟 `LnvAudioPosition`（`01-time-and-clocks.md`）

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
    float               playback_rate;      /* effective content-time rate (0.0 when paused/stopped; e.g. 1.5 at 1.5x) */
    int64_t             device_latency_ns;  /* hardware/driver output latency subtracted from raw playback position */
    int64_t             dsp_latency_ns;     /* inherent DSP latency (limiter lookahead + stretch input/output latency) */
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

#### 关键时钟规则
1. **延迟补偿公式**：`content_ns = raw_stream_ns - (device_latency_ns + dsp_latency_ns)`（钳位 `>= 0`）；其中 `dsp_latency_ns` 在启用 `Signalsmith Stretch` 时实时纳入 `inputLatency() + outputLatency()`（折算为源内容时间），在启用前视限幅器时纳入限幅前视窗口，使变速 `0.5×–2.0×` 下内容时钟与实际听感输出误差 `< 10 ms`（`02-audio.md` §10）。
2. **`generation` 语义**：发生以下任一事件时 `generation` 严格递增：
   - 调用 `lnv_audio_stream_seek_reset(output, stream, new_content_ns)`（冲刷 PCM 环并重置内容时间锚点）；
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
    uint32_t size;
    LnvAudioEngineFlags flags;
} LnvAudioEngineDesc;

typedef struct LnvAudioDeviceInfo {
    char     id[128];               /* opaque stable UTF-8 device ID for LnvAudioOutputDesc::device_id */
    char     name[256];             /* human-readable UTF-8 device name */
    bool     is_default;
    uint32_t native_sample_rate;    /* 0 if unknown */
    uint32_t native_channels;       /* 0 if unknown */
} LnvAudioDeviceInfo;

/** @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO. @ownership Caller owns `*out_engine`. @thread owner-thread */
LNV_API LnvResult lnv_audio_engine_create(LnvContext *ctx, const LnvAudioEngineDesc *desc, LnvAudioEngine **out_engine);
/** @return None. @ownership Releases `engine`. @thread owner-thread */
LNV_API void      lnv_audio_engine_destroy(LnvAudioEngine *engine);

/**
 * Enumerate available playback devices. Passing `out_devices == NULL` or `max == 0` writes the
 * device count to `*out_count`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_IO.
 * @ownership Writes up to `max` entries into caller-owned `out_devices`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_audio_engine_list_devices(LnvAudioEngine *engine, LnvAudioDeviceInfo *out_devices,
                                                uint32_t max, uint32_t *out_count);

/**
 * Probe whether `device_id` (NULL = default) supports `spec` under `mode` (caches exclusive probe results).
 * @return LNV_OK if supported, LNV_ERR_UNSUPPORTED / LNV_ERR_BUSY / LNV_ERR_NOT_FOUND otherwise.
 * @ownership Pure query (may cache probe results inside `engine`).
 * @thread owner-thread
 */
LNV_API LnvResult lnv_audio_engine_probe_format(LnvAudioEngine *engine, const char *device_id,
                                                LnvAudioMode mode, LnvAudioSpec spec);
```

#### 5.2 输出设备打开、热插拔策略、轮询与离线渲染

```c
typedef uint32_t LnvAudioDisconnectPolicy;
#define LNV_AUDIO_ON_DISCONNECT_PAUSE             0u /* music player default: pause streams, keep content clock */
#define LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT 1u /* game default: reopen default device and continue */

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
    uint32_t                 desired_period_frames;    /* 0 = backend default (hint for LOW_LATENCY / offline) */
    bool                     follow_default_device;    /* STANDARD only (default true when device_id == NULL) */
    bool                     allow_exclusive_fallback; /* LOW_LATENCY only: allow exclusive event if IAudioClient3 absent */
    LnvAudioDisconnectPolicy disconnect_policy;
    LnvAudioEventFn          on_event;                 /* invoked ONLY inside lnv_audio_output_poll on owner-thread */
    void                    *user;
} LnvAudioOutputDesc;

LNV_API LnvResult lnv_audio_output_open(LnvAudioEngine *engine, const LnvAudioOutputDesc *desc, LnvAudioOutput **out_output);
LNV_API void      lnv_audio_output_close(LnvAudioOutput *output);

/**
 * Drain audio-thread status/clock snapshots, update LnvClockMap, reclaim retired epochs, handle
 * pending device hot-plug rebuilds, and fire `on_event` callbacks. Call once per frame on owner-thread.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Non-blocking on owner-thread.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_audio_output_poll(LnvAudioOutput *output);

LNV_API LnvResult   lnv_audio_output_chain_info(const LnvAudioOutput *output, LnvAudioChainInfo *out_info);
LNV_API LnvAudioBus lnv_audio_output_master_bus(const LnvAudioOutput *output);

/**
 * Deterministic offline rendering for engines created with LNV_AUDIO_ENGINE_OFFLINE.
 * Runs the exact same real-time audio callback path into `out_pcm` (`frame_count` interleaved frames
 * in `device_spec.format`), advancing the simulated hardware clock by `frame_count / sample_rate`.
 * Used by CI real-time allocation/lock probes and `B-AUDIO-DSP` benchmarks.
 * @return LNV_OK, LNV_ERR_PRECONDITION (not offline engine), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
 * @ownership Writes into caller-owned `out_pcm`.
 * @thread owner-thread
 */
LNV_API LnvResult lnv_audio_output_render_offline(LnvAudioOutput *output, void *out_pcm, uint32_t frame_count);
```

#### 5.3 音频流（推环模式，与 Media 解耦）

```c
typedef struct LnvAudioStreamDesc {
    uint32_t     size;
    LnvAudioSpec source_spec;         /* PCM format, sample rate, channels fed via write_pcm */
    LnvAudioBus  bus;                 /* {0} = master bus */
    uint32_t     ring_capacity_frames;/* 0 = mode default (200 ms STANDARD/CREATIVE, 40 ms LOW_LATENCY) */
    float        initial_gain;        /* linear gain; must be 1.0f in BITPERFECT */
    float        initial_pan;         /* [-1.0, 1.0]; must be 0.0f in BITPERFECT */
} LnvAudioStreamDesc;

LNV_API LnvResult lnv_audio_stream_create(LnvAudioOutput *output, const LnvAudioStreamDesc *desc, LnvAudioStream *out_stream);
LNV_API void      lnv_audio_stream_destroy(LnvAudioOutput *output, LnvAudioStream stream);

/* Transport & parameters ([owner-thread], posted to command ring) */
LNV_API LnvResult lnv_audio_stream_play(LnvAudioOutput *output, LnvAudioStream stream);
LNV_API LnvResult lnv_audio_stream_pause(LnvAudioOutput *output, LnvAudioStream stream);
LNV_API LnvResult lnv_audio_stream_stop(LnvAudioOutput *output, LnvAudioStream stream);
/**
 * Flush queued PCM ring, reset stream content clock anchor to `content_ns`, and increment `generation`.
 * Caller/feeder should stop pushing old-position frames before calling this, then resume pushing from new position.
 */
LNV_API LnvResult lnv_audio_stream_seek_reset(LnvAudioOutput *output, LnvAudioStream stream, int64_t content_ns);

LNV_API LnvResult lnv_audio_stream_set_gain(LnvAudioOutput *output, LnvAudioStream stream, float linear_gain);
LNV_API LnvResult lnv_audio_stream_set_pan(LnvAudioOutput *output, LnvAudioStream stream, float pan);
LNV_API LnvResult lnv_audio_stream_set_muted(LnvAudioOutput *output, LnvAudioStream stream, bool muted);
LNV_API LnvResult lnv_audio_stream_position(const LnvAudioOutput *output, LnvAudioStream stream, LnvAudioPosition *out_pos);

/* PCM feeder SPSC ring ([feeder-thread]: single dedicated writer thread per stream, lock-free) */
LNV_API uint32_t  lnv_audio_stream_writable_frames(const LnvAudioOutput *output, LnvAudioStream stream);
/**
 * Push up to `frame_count` interleaved PCM frames matching `source_spec` into the stream's SPSC ring.
 * Never blocks; writes actual accepted frame count to `*out_written`.
 * @thread feeder-thread (single writer)
 */
LNV_API LnvResult lnv_audio_stream_write_pcm(LnvAudioOutput *output, LnvAudioStream stream,
                                             const void *pcm, uint32_t frame_count, uint32_t *out_written);
/** Mark end-of-stream so audio thread transitions PLAYING -> DRAINING -> ENDED after draining buffered frames. */
LNV_API LnvResult lnv_audio_stream_mark_eos(LnvAudioOutput *output, LnvAudioStream stream);
```

#### 5.4 混音总线、DSP 节点与分析抽头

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
#define LNV_AUDIO_DSP_STRETCH 3u /* Signalsmith Stretch: tempo 0.5..2.0x, pitch -12..+12 semitones (CREATIVE only) */

typedef uint32_t LnvAudioEqBandType;
#define LNV_AUDIO_EQ_PEAK      0u
#define LNV_AUDIO_EQ_LOW_SHELF 1u
#define LNV_AUDIO_EQ_HIGH_SHELF 2u
#define LNV_AUDIO_EQ_LOW_PASS  3u
#define LNV_AUDIO_EQ_HIGH_PASS 4u

typedef struct LnvAudioEqBand {
    LnvAudioEqBandType type;
    float frequency_hz;
    float gain_db;      /* [-24.0, +24.0] */
    float q;            /* > 0.0 */
    bool  enabled;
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
    LnvAudioStream  stream; /* attach to stream XOR bus; exactly one must be non-null */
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

/* Non-invasive analysis tap (allowed in all modes including BITPERFECT since read-only on output copy?
 * NOTE: in BITPERFECT, tap observes a read-only copy without modifying integer samples — see Open Question #2) */
typedef uint32_t LnvAudioFftWindow;
#define LNV_AUDIO_WINDOW_HANN            0u
#define LNV_AUDIO_WINDOW_BLACKMAN_HARRIS 1u

typedef struct LnvAudioTapDesc {
    uint32_t          size;
    LnvAudioBus       bus;             /* {0} = master bus */
    uint32_t          fft_size;        /* power of 2 in [512, 16384]; 0 = metering only (no FFT) */
    LnvAudioFftWindow window;
    bool              a_weighting;
    float             smoothing;       /* [0.0, 0.99] exponential time smoothing */
} LnvAudioTapDesc;

typedef struct LnvAudioMeter {
    float    peak_db[LNV_AUDIO_MAX_CHANNELS];
    float    rms_db[LNV_AUDIO_MAX_CHANNELS];
    uint32_t channels;
    uint64_t dropped_frames;
} LnvAudioMeter;

LNV_API LnvResult lnv_audio_tap_create(LnvAudioOutput *output, const LnvAudioTapDesc *desc, LnvAudioTap *out_tap);
LNV_API void      lnv_audio_tap_destroy(LnvAudioOutput *output, LnvAudioTap tap);
/** Read latest Peak/RMS meter values (non-blocking, owner-thread). */
LNV_API LnvResult lnv_audio_tap_read_meter(LnvAudioOutput *output, LnvAudioTap tap, LnvAudioMeter *out_meter);
/**
 * Drain latest PCM block from the tap ring and compute magnitude spectrum in dBFS (`fft_size/2 + 1`
 * bins) using KISS FFT on the calling thread (owner-thread or dedicated analysis thread).
 * @return LNV_OK, LNV_ERR_PRECONDITION (fft_size == 0), LNV_ERR_INVALID_ARGUMENT.
 */
LNV_API LnvResult lnv_audio_tap_read_spectrum(LnvAudioOutput *output, LnvAudioTap tap,
                                              float *out_bins_db, uint32_t bin_count, uint32_t *out_written);
```

#### 5.5 非实时音频分析辅助（波形金字塔与自研 BPM）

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

typedef struct LnvAudioWaveform LnvAudioWaveform; /* immutable peak pyramid; owned by caller */

/** Incremental streaming builder so Media decoder can feed chunks on a worker thread without loading whole file into RAM. */
typedef struct LnvAudioWaveformBuilder LnvAudioWaveformBuilder;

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
    float bpm;         /* detected tempo (e.g. 60.0..200.0); 0 if undetermined */
    float phase_sec;   /* estimated first beat offset in seconds */
    float confidence;  /* [0.0, 1.0] */
} LnvAudioBpmResult;

/**
 * Self-written onset-strength + comb/autocorrelation BPM estimator (KISS FFT, zero GPL).
 * Expects mono or interleaved F32 PCM (typically a 30–60 s excerpt from a worker thread).
 * @thread any-thread
 */
LNV_API LnvResult lnv_audio_bpm_detect(LnvContext *ctx, const float *interleaved_pcm, uint32_t frame_count,
                                       uint32_t sample_rate, uint32_t channels, LnvAudioBpmResult *out_result);
```

---

## 兼容性

- **全新可选模块**：`LNV_ENABLE_AUDIO`（默认 OFF，待 Phase 3 按需开启；关闭时对现有 Core/GPU/Platform/Render2D/Text/UI/App 零影响、零链接）；
- **Core 与 `07-memory-and-lifetime.md`**：直接复用 Phase 1 已入库的 `LnvClockMap`（零 Core ABI 变动）；仅在 `07-memory-and-lifetime.md` §1 将 `0x60–0x6F` 明确划为 Audio `0x60–0x67` / Media `0x68–0x6F`。

---

## 备选方案

1. **流数据源采用"音频回调内直接拉取回调（pull callback）"vs"非实时推入 SPSC 环（push ring）"**：
   - 若把解码/拉取回调暴露给用户并在 `[audio-thread]` 上执行，极易被用户代码引入文件 IO、锁或堆分配，直接破坏实时安全；
   - 采用每流 SPSC PCM 环（`lnv_audio_stream_write_pcm`）将解码与实时音频彻底隔离在不同线程，Audio 内部也无需暴露不可控的实时用户回调。
2. **`BITPERFECT` 下是否允许 `volume == 1.0` 走浮点混音再转回整数**：
   - 依 `02-audio.md` §3 规范：float32 无法精确表示 32-bit 整数 PCM，因此本 RFC 强制 `BITPERFECT` 走整数直通环，不经浮点混音器。

---

## 测试计划（获批后在 `T3-AUD-01` / `T3-AUD-02` / `T3-VAL-01` 执行）

1. **实时零分配与零锁探针（CI 强制）**：在离线引擎 `LNV_AUDIO_ENGINE_OFFLINE` 下，测试程序替换全局 C++ `operator new`/`delete`、钩住 `malloc`/`realloc`/`calloc`/`free` 并接入 `LnvAllocator` 计数与锁探针，在开启 10 段 EQ + 前视限幅 + `Signalsmith Stretch` + 频谱抽头的状态下连续运行 1,000 次 `lnv_audio_output_render_offline`（每块 256 帧），断言 **0 分配、0 锁、0 日志**；另注入 `configure()` 内存不足验证捕获 `std::bad_alloc` 并返回 `LNV_ERR_OUT_OF_MEMORY`。
2. **`BITPERFECT` 严格直通校验单元测试（`ADR-0013` 条件 2）**：
   - 构造假设备描述验证 `internalFormat` / 声道 / 采样率 / 转换器非直通任一项不匹配均返回 `LNV_ERR_UNSUPPORTED`；
   - 离线验证 S16 / S24_PACKED / S24_IN_32 / S32 输入经 `BITPERFECT` 输出逐字节一致；尝试挂接 DSP 或设 `gain != 1.0` 返回 `LNV_ERR_PRECONDITION`。
3. **内容时钟与 `generation` 单元测试**：模拟 ±100 ppm 漂移 + 1 ms 抖动、Seek、暂停/恢复、欠载、设备热切换与 0.5×–2.0× 变速，验证 `LnvAudioPosition` 延迟补偿误差 `< 10 ms` 且 `generation` 正确递增。
4. **DSP 与分析单测**：EQ 扫频响应、限幅器防削波（峰值 ≤ `ceiling_db`）、`KISS FFT` 正弦波峰值 bin 与能量守恒、波形金字塔 min/max 与多级下采样精确一致、合成节拍音轨（90 / 120 / 140 BPM）检测误差 ≤ 1 BPM。
5. **基准 `B-AUDIO-DSP`**：离线 10 段 EQ + 变速变调 + FFT 回调 CPU 占比与实时零分配报告接入 `tools/bench/bench.py`。
6. **实机人工验收（负责人）**：硬件 `BITPERFECT` 回采、低延迟回环、变速变调主观盲听、USB/蓝牙热插拔。

---

## 未决问题（请 Claude 决定）

1. **`Signalsmith Stretch` 是否只允许在 `CREATIVE` 模式创建，还是也允许在 `STANDARD` 模式创建？**
   - Neon 建议：允许在 `STANDARD` 与 `CREATIVE` 创建（播放器在普通共享模式下也常需要 0.75×/1.25× 变速练耳或听播客，不必为了改个倍速就重开音频输出设备；仅在 `BITPERFECT` 与 `LOW_LATENCY` 下禁止并返回 `LNV_ERR_PRECONDITION`）。
2. **`BITPERFECT` 模式下是否允许挂接只读 `LnvAudioTap`（用于频谱/电平可视化）？**
   - Neon 建议：**允许**，前提是 `LnvAudioTap` 只对送入 DAC 的整数样本做只读拷贝并转浮点写入独立分析环，**绝不修改或延迟**送往设备的原始整数样本（满足 bit-perfect 逐样本透明，同时播放器在 Hi-Fi 直通模式下依然能展示实时频谱与电平表）。
3. **是否需要同时提供"只读硬件输出回调的同步事件"还是保持全部事件仅在 `lnv_audio_output_poll` 派发？**
   - Neon 建议：保持全部 `on_event` 仅在属主线程 `lnv_audio_output_poll` 中派发，避免任何回调从系统音频线程或设备通知线程乱入用户代码。
