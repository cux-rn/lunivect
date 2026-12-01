# Multimedia 02 · Audio 音频系统

> 状态：Phase 0 草案 · 2026-12-01 · 实现阶段：Phase 4（PoC-A 可提前）

## 1. 结构

```
应用 / Media / Game2D
   │ 非实时线程 API（lnv_audio_*）
   ▼
命令环（SPSC，固定大小 POD）────────────────► 音频线程
                                                 │
                                    ┌────────────┴────────────┐
                                    │ 混音图（预编译的节点数组）  │
                                    │ 声部/流 → DSP 节点 → 总线 │
                                    │ → 主输出 → 格式转换 → 设备 │
                                    └────────────┬────────────┘
状态环（SPSC：位置、电平、分析块）◄──────────────┘
   │
设备层：miniaudio 后端（WASAPI / Core Audio / PipeWire·Pulse·ALSA / AAudio）
        + 平台直连补充（时钟时间戳、独占模式细节）
```

## 2. 四种用途的明确区分

| 用途 | 播放模式 | 关注点 |
|---|---|---|
| Hi-Fi 播放（音乐播放器） | `BITPERFECT` 或 `STANDARD` | 信号链透明度、格式匹配、无重采样 |
| 普通多媒体（UI 音效、视频伴音） | `STANDARD` | 稳定、低功耗、与系统混音共存 |
| 实时音游 | `LOW_LATENCY` | 输出延迟、时钟精度、零欠载 |
| 音频处理与创作 | `CREATIVE` | 高质量 DSP、变速变调、分析 |

## 3. 播放模式与信号链关系（规范性）

| 模式 | 设备访问 | 输出格式 | 重采样 | DSP/音量 | 是否 bit-perfect |
|---|---|---|---|---|---|
| `BITPERFECT` | **独占**（WASAPI 独占 / Core Audio 独占 hog + 设置设备采样率 / ALSA `hw:` 直连） | 与源**相同**的采样率与位深（整数 PCM）；设备不支持时**拒绝播放并说明原因**，不静默降级 | 禁止 | 全部禁止（含软件音量、EQ、淡入淡出、变速） | **是**，前提：系统驱动/硬件本身不做处理（无法由软件验证，UI 中如实说明） |
| `STANDARD` | 共享 | 系统混音格式（通常 float32 / 48 kHz） | 需要时高质量重采样 | 允许 | 否 |
| `LOW_LATENCY` | 共享低延迟（WASAPI `IAudioClient3` 小周期，若驱动支持）或独占事件模式；Android AAudio 低延迟性能模式 | 设备原生格式 | 尽量避免（以设备采样率生成音频） | 允许（实时安全的节点） | 否 |
| `CREATIVE` | 任意 | 任意 | 允许 | 允许（含变速变调） | 否 |

关于 32-bit float（**禁止误导性宣传**）：

- float32 有 24 位有效尾数，能**精确表示** ≤ 24-bit 的整数 PCM；在增益恰为 1.0、无任何处理、转换实现正确的前提下，经 float 再转回整数可以无损。
- float32 **不能**精确表示全部 32-bit 整数 PCM。
- 一旦有重采样、音量 ≠ 1.0、EQ、抖动、变速变调，就不再是 bit-perfect，无论内部精度多高。
- 因此 `BITPERFECT` 模式的数据路径使用**整数直通**（解码器输出 → 设备缓冲），不经过 float 混音器。

播放器 UI 必须显示：当前模式、源格式、设备格式、信号链是否透明（"透明 / 已重采样 44.1→48 kHz / 已应用 EQ"）。

## 4. 实时安全规则（强制）

音频线程（设备回调）内**禁止**：堆分配与释放、加锁等待（含 `printf`、日志格式化）、文件/网络 IO、等待 GUI 或 GPU、调用可能阻塞的系统 API、无界循环。
允许：读写预分配内存、无锁环、原子操作、有界 DSP。

实现手段：

- 混音图在非实时线程编译为**扁平节点数组**，原子指针交换给音频线程；旧图在音频线程确认不再使用后由非实时线程释放（epoch 机制）。
- 解码在解码线程进行，PCM 写入每声部的无锁环形缓冲（默认 200 ms 容量，LOW_LATENCY 下可降低）。
- 欠载：输出静音（或 BITPERFECT 下输出零样本）并计数，不阻塞；欠载计数与位置跳变上报诊断。

## 5. 设备管理

| 场景 | 行为 |
|---|---|
| 枚举 | 名称、ID、默认标志、支持的格式（独占模式下逐格式探测，缓存结果） |
| 跟随默认设备 | `STANDARD` 默认开启：系统默认设备变化时自动迁移 |
| 设备断开 | 策略可配：暂停（音乐播放器默认）/ 切到默认设备继续（游戏默认）；在非实时线程重建流，内容时钟保持连续 |
| 独占被拒（设备被占用、格式不支持） | 返回明确错误 + 原因，由应用决定是否回落到 `STANDARD` 并提示用户 |
| 采样率变化（用户在系统设置中修改） | 视为设备重建 |

## 6. DSP 与分析

| 组件 | 方案 |
|---|---|
| 重采样 | 高质量带限（多相 FIR / 窗函数 sinc），质量档可选；实时档用较短滤波器。miniaudio 内置重采样器质量需 PoC-A 评估（若不足则自研或引入成熟库） |
| 音量 | float 增益，参数平滑（约 5 ms 斜坡，防"拉链噪声"）；dB 与线性映射 |
| 均衡器 | 双二阶（biquad）级联：峰值/搁架/高低通；10 段图示 EQ 与参数 EQ |
| 限幅/压缩 | 前视限幅器（防削波，EQ 增益后自动启用） |
| 独立变速变调 | Signalsmith Stretch（MIT）；速率 0.5×–2.0×、音高 ±12 半音独立；固有延迟上报给内容时钟 |
| FFT | PFFFT 或 KISS FFT（PoC 比较性能），窗口：Hann/Blackman-Harris，大小 512–16384 |
| 频谱 | 分析抽头（不影响输出）→ 无锁环 → 工作线程 FFT → UI 每帧取最新结果；对数频率轴、可选 A 计权、时间平滑 |
| 波形 | 文件级预计算峰值金字塔（每级 min/max，256 样本/桶起），工作线程生成并缓存到磁盘 |
| BPM 检测 | 自研：起音强度包络 → 自相关/梳状滤波节拍图 → 候选 BPM 与相位；输出置信度。不使用 GPL 库（aubio 为 GPL） |

## 7. 解码（音频）

| 格式 | 来源 |
|---|---|
| WAV、FLAC、MP3 | miniaudio 内置解码器（dr_libs 系，Unlicense/MIT-0） |
| Ogg Vorbis、Opus | 可选：libvorbis/libopus（BSD 类）——依赖评估后加入 |
| AAC、ALAC | 平台解码（Media Foundation / AudioToolbox / MediaCodec）；ALAC 也可用开源实现（Apache-2.0，待核验） |
| 其他 | Media 模块 FFmpeg 后端（可选） |

所有解码器输入为不可信数据：fuzz、长度与采样数上限、元数据（标签、封面图）解析同样受限。

## 8. 延迟目标（初步，PoC-A/PoC-8 用回环测量验证，**非实测**）

| 平台/模式 | 目标输出延迟 |
|---|---|
| Windows `LOW_LATENCY`（共享，IAudioClient3 可用时） | ≤ 10 ms |
| Windows 独占事件模式 | ≤ 6 ms |
| macOS（256 帧缓冲 @48 kHz） | ≤ 10 ms |
| Android AAudio 低延迟（设备相关） | 报告值，不设统一目标 |

测量方法：硬件回环（输出接输入）或外部麦克风 + 光电传感器；软件内的"设备报告延迟"只作参考，不作为基准结果。

## 9. API 草案（节选）

```c
LnvResult lnv_audio_engine_create(LnvContext *ctx, const LnvAudioEngineDesc *d, LnvAudioEngine **out);
LnvResult lnv_audio_output_open(LnvAudioEngine *e, const LnvAudioOutputDesc *d, LnvAudioOutput **out);
/* d->mode = LNV_AUDIO_MODE_BITPERFECT / STANDARD / LOW_LATENCY / CREATIVE; d->device_id; d->exclusive_fallback */
LnvResult lnv_audio_stream_create(LnvAudioOutput *o, const LnvAudioStreamDesc *d, LnvAudioStream *out); /* 句柄 */
void      lnv_audio_stream_play(LnvAudioStream s);                       /* [owner-thread]，命令入环 */
LnvResult lnv_audio_stream_position(LnvAudioStream s, LnvAudioPosition *out); /* 内容时钟 + generation + 映射 */
LnvResult lnv_audio_output_chain_info(LnvAudioOutput *o, LnvAudioChainInfo *out); /* 透明性报告 */
```

## 10. 验收（Phase 4）

- [ ] BITPERFECT：以 16/24-bit、44.1/48/96 kHz 测试文件播放，通过 SPDIF/USB 回采（或驱动级回环）与源逐样本比对一致（需要硬件，测试方法写入基准规范）。
- [ ] 72 小时连续播放零欠载（STANDARD），工作集无增长。
- [ ] 播放中拔插 USB/蓝牙设备 100 次无崩溃、无死锁。
- [ ] 音频线程静态/运行时检查零违规。
- [ ] 变速 0.5×–2.0× 时内容时钟与实际输出误差 < 10 ms。
