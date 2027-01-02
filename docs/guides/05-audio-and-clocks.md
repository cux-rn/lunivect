# 5. Audio 音频播放与时钟同步

`Lunivect::Audio` 提供跨平台低延迟音频输出、无锁命令与环形缓冲供流、总线/DSP 管线以及音频时钟输出，适合音乐播放器、音游与多媒体工具。

完整接口见 [Audio API 参考](../api/reference/audio.md) 与 [RFC-0012](../rfc/0012-audio-api.md)；完整示例见 [`apps/player-demo/`](../../apps/player-demo/)。

## 5.1 四种播放模式选择

在 `LnvAudioOutputDesc::mode` 中指定输出模式（详见 `include/lunivect/audio.h` 与 [RFC-0012 §3.2](../rfc/0012-audio-api.md)）：

| 模式 | 语义与 DSP 约束 | 平台设备配置与支持边界 |
|---|---|---|
| `LNV_AUDIO_MODE_STANDARD` | 默认共享系统混音模式；支持最多 64 条流、16 条总线、高质量重采样、EQ、限幅器、分析抽头与 `LNV_AUDIO_DSP_STRETCH` | Windows WASAPI 共享、macOS Core Audio 共享、Linux PulseAudio/PipeWire、Android AAudio 共享；默认跟随系统默认设备 |
| `LNV_AUDIO_MODE_LOW_LATENCY` | 低延迟设备配置；允许实时安全多流混音与 EQ/限幅，**禁止高延迟 `LNV_AUDIO_DSP_STRETCH`**（返回 `LNV_ERR_PRECONDITION`） | Windows WASAPI `IAudioClient3` 最小周期（可配 `allow_exclusive_fallback`）、macOS Core Audio 最小安全缓冲（128–256 帧）、Linux 低延迟缓冲、Android AAudio `LOW_LATENCY` |
| `LNV_AUDIO_MODE_CREATIVE` | 面向编曲/DJ/互动音频：结合低延迟设备配置与完整多总线、EQ、限幅及 `LNV_AUDIO_DSP_STRETCH` | 与 `LNV_AUDIO_MODE_LOW_LATENCY` 同级低延迟设备配置（支持 `desired_period_frames`），内部统一 `LNV_AUDIO_FMT_F32` 混音 |
| `LNV_AUDIO_MODE_BITPERFECT` | 整数逐样本无损直通：仅 1 条流，禁止重采样/DSP/子总线/软件增益（允许主总线只读 `LnvAudioTap` 与硬件音量），绝不静默降级 | Windows WASAPI 独占（`S16`/`S24_PACKED`/`S32`）；macOS Core Audio Hog 模式 + 物理整数格式（有效位宽 ≤ 24，`S32` 满 32 位返回 `LNV_ERR_UNSUPPORTED`）；Linux 仅 ALSA `hw:` 直连；Android 1.0 返回 `LNV_ERR_UNSUPPORTED` |

当 `mode = LNV_AUDIO_MODE_STANDARD` 或 `LNV_AUDIO_MODE_CREATIVE` 且流采样率与设备原生采样率不一致时，自动经内置 `SpeexDSP` 高质量重采样器（稳态零分配）转换；可通过 `lnv_audio_output_chain_info` 读取 `LnvAudioChainInfo` 向用户展示真实信号链状态。

## 5.2 实时音频线程铁律

Lunivect 音频引擎严格分离**属主控制线程**、**供流线程**与**实时音频回调线程**：
- 属主线程负责创建/销毁输出、流、总线、DSP 与抽头，以及调用 `lnv_audio_output_poll` 派发事件；
- 每条流的 PCM 由该流唯一的**供流线程**（feeder thread，可以是解码线程，也可以就是属主线程）通过 `lnv_audio_stream_write_pcm`、`lnv_audio_stream_writable_frames` 与 `lnv_audio_stream_mark_eos` 写入；同一条流同时只能有一个写入者（单生产者 SPSC 环），并且在 `lnv_audio_stream_destroy` / `lnv_audio_output_close` 之前，供流线程必须已经停止调用这些函数（[RFC-0012](../rfc/0012-audio-api.md) §2）；
- **实时音频回调路径绝不分配堆内存、绝不加阻塞锁、绝不做文件/网络 IO、绝不格式化日志**；
- 属主线程与音频线程通过无锁 SPSC 命令队列与快照原子序号（seqlock）通信，确保零欠载与零数据竞争。

## 5.3 基本播放流程

```c
#include "lunivect/audio.h"

LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
LnvAudioOutputDesc od = lnv_audio_output_desc_default();
LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
LnvAudioEngine *engine = NULL;
LnvAudioOutput *output = NULL;
LnvAudioStream stream = {0u};
LnvResult r;

r = lnv_audio_engine_create(ctx, &ed, &engine);
if (r != LNV_OK) goto fail;

od.mode = LNV_AUDIO_MODE_STANDARD;
r = lnv_audio_output_open(engine, &od, &output);
if (r != LNV_OK) goto fail;

sd.source_spec.format = LNV_AUDIO_FMT_F32;
sd.source_spec.sample_rate = 48000u;
sd.source_spec.channels = 2u;
r = lnv_audio_stream_create(output, &sd, &stream);
if (r != LNV_OK) goto fail;
r = lnv_audio_stream_play(output, stream);
if (r != LNV_OK) goto fail;
/* The stream's feeder thread (a decoder thread, or this one) now keeps calling
 * lnv_audio_stream_write_pcm(output, stream, ...); the owner thread calls lnv_audio_output_poll. */

fail:
if (r != LNV_OK) fprintf(stderr, "audio: %s: %s\n", lnv_result_name(r), lnv_context_last_error(ctx));
/* At shutdown, after the feeder thread has stopped writing: */
lnv_audio_stream_destroy(output, stream);   /* accepts {0} */
lnv_audio_output_close(output);             /* accepts NULL */
if (engine != NULL) lnv_audio_engine_destroy(engine);
```

- **内置稳定 DSP（`@stability stable`）**：总线（`LnvAudioBus`、`lnv_audio_bus_create`）、级联双二阶均衡器与前视砖墙限幅器（`LnvAudioDsp`、`lnv_audio_dsp_create`）与无锁频谱抽头（`LnvAudioTap`、`lnv_audio_tap_read_spectrum`，KISS FFT）；
- **时钟同步（`LnvClockMap`）**：从 `lnv_audio_stream_position` 读取 `LnvAudioPosition`（配合任意线程可用的 `lnv_audio_position_at` 推算显示呈现时刻内容位置），或喂入 Core 的 `LnvClockMap` 驱动歌词滚动、动画时间线（`LnvTimeline`）与音游判定。

## 5.4 `@stability experimental` 边界说明

在 1.0 稳定化范围（[`specs/1.0-stable-scope.md`](../../specs/1.0-stable-scope.md)）中：
- `Lunivect::Audio` 的核心播放、时钟、总线、EQ、限幅与频谱抽头为 **`@stability stable`**；
- 独立变速变调（`LNV_AUDIO_DSP_STRETCH` / `LnvAudioStretchParams` / `lnv_audio_dsp_set_stretch`）、波形金字塔构建器（`LnvAudioWaveformBuilder` / `lnv_audio_waveform_builder_create`）以及整个 `Lunivect::Media`（音频/视频解码、字幕、`VideoView`）与 `Lunivect::Game2D` 模块在 1.0 中标注为 **`@stability experimental`**，可在 1.x 次版本中按需演进。

下一步：[6. 嵌入既有 D3D11 / Vulkan / Metal / OpenGL 引擎](06-embedding.md)。
