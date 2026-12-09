# ADR-0013: Audio 设备后端与基础音频解码选型

- 状态：**Accepted（2026-12-09，Claude）**
- 日期：2026-12-09
- 提出：Neon（T3-ADR-01，Phase 3 准备）
- 审定：Claude（首席架构师，依据 `DECISIONS.md` 2026-12-04 授权）
- 关联：`docs/multimedia/02-audio.md`、`docs/multimedia/03-media.md`、`docs/multimedia/01-time-and-clocks.md`、`docs/architecture/14-dependencies.md`、`docs/tasks/phase3-taskbook.md`（T3-DEP-01、T3-AUD-01、T3-MED-01）

---

## 背景

Phase 3 的 Audio 模块需要跨 Windows、macOS、Linux、Android（以及未来 iOS）提供四类能力（`02-audio.md` §2–§7）：

1. **四种明确区分的播放模式**：`BITPERFECT`（独占整数直通、禁止重采样与软件 DSP）、`STANDARD`（共享混音、默认设备热切换）、`LOW_LATENCY`（WASAPI `IAudioClient3` 小周期 / 独占事件 / AAudio 低延迟）、`CREATIVE`（DSP 与变速变调）；
2. **高精度内容时钟**：将已播放采样位置映射到单调时钟（需要硬件/驱动层播放位置与时间戳，用于音游判定与音画/频谱同步）；
3. **严格实时安全**：设备回调内零堆分配、零加锁等待、零 IO、零日志格式化；
4. **基础无版税/常见音频格式解码**：WAV、FLAC、MP3（不可信输入须配边界检查与 fuzz）；同时保持轻量、可静态链接、无 GPL/AGPL 依赖、关闭 `LNV_ENABLE_AUDIO` 时零链接。

在起草 `RFC-0012`（Audio 公共 API）前，需先确定设备后端与基础解码方案。

---

## 候选实地核查（2026-12-09）

以下全部信息均于 2026-12-09 通过 GitHub API 与实地下载候选源码/许可证文件至临时目录核验（**未入库**）；静态体积使用本机 MSVC 19.44 `/O2 /MD /GL /LTCG /OPT:REF /OPT:ICF`（Windows x64 Release）相对空 `main()` 可执行文件实测。

### 1. 音频设备后端候选对比

| 候选 | 核验版本与近一年维护 | 许可证（SPDX，已读原文） | 平台覆盖 | 独占 / BITPERFECT 能力 | 低延迟与硬件时钟时间戳 | 体积（x64 静态增量） |
|---|---|---|---|---|---|---|
| **miniaudio** (`mackron/miniaudio`) | **0.11.26**（最近提交 `2026-11-24`，近一年持续维护） | **Unlicense OR MIT-0**（双许可，无署名义务） | Win (WASAPI/DSound/WinMM)、macOS/iOS (Core Audio)、Linux (PulseAudio/ALSA/JACK/OSS)、Android (AAudio/OpenSL ES) | **WASAPI**：支持 `MA_AUDCLNT_SHAREMODE_EXCLUSIVE`、`noAutoConvertSRC`、S16/S24/S32 整数格式；<br>**ALSA**：支持 `hw:CARD=...,DEV=...` 独占直连；<br>**AAudio**：支持 `AAUDIO_SHARING_MODE_EXCLUSIVE`；<br>**Core Audio 缺口**：支持 `allowNominalSampleRateChange`（切换硬件采样率），**未实现 `kAudioDevicePropertyHogMode` 独占锁**；<br>**Linux 缺口**：0.11.26 无原生 `ma_backend_pipewire`（走 `pipewire-pulse` 或 ALSA `hw:`） | **WASAPI** 已实现 `IAudioClient3::InitializeSharedAudioStream` 低延迟共享；<br>**缺口**：`ma_device_data_proc` 回调**不传硬件呈现时间戳**；但 `ma_device` 公开底层句柄（`wasapi.pAudioClientPlayback`、`coreaudio.audioUnitPlayback`、`alsa.pPCMPlayback`、`aaudio.pStreamPlayback`），可用薄平台补充读取 `IAudioClock::GetPosition` / `AudioTimeStamp` / `snd_pcm_htimestamp` / `AAudioStream_getTimestamp` | 实测：**+156.5 KiB**（仅设备层：`MA_NO_DECODING/ENCODING/GENERATION/ENGINE/NODE_GRAPH/RESOURCE_MANAGER`）；<br>含内置 WAV/FLAC/MP3 解码：**+352.0 KiB**（单头文件 4.16 MB 源码） |
| **cubeb** (`mozilla/cubeb`) | 主干 `cubeb-0.2` 后持续提交（最近 `2026-12-08`，Firefox 维护） | **ISC**（已读 `LICENSE`） | Win (WASAPI)、macOS (AudioUnit)、Linux (Pulse/ALSA/JACK/OSS)、Android (AAudio/OpenSL) | **不支持**独占 `BITPERFECT` 整数直通（设计目标是浏览器共享混音，强制系统混音格式） | 提供 `cubeb_stream_get_position` 与 `cubeb_stream_get_latency`，但粒度为帧计数而非原始硬件 QPC/HostTime；不含解码器 | 未编测（多文件 C/C++17 + 部分后端用 Rust `cubeb-coreaudio-rs`/`cubeb-pulse-rs`，引入工具链复杂度） |
| **RtAudio** (`thestk/rtaudio`) | **6.0.1**（最近提交 `2026-12-02`） | **MIT-like**（已读 `LICENSE`） | 仅桌面（Win/macOS/Linux），**无 Android / iOS** | WASAPI 支持独占；Core Audio 无 hog；无解码器 | 回调提供软件流时间，无原生硬件呈现时间戳接口 | C++ 类库（不覆盖移动端，淘汰） |
| **PortAudio** (`PortAudio/portaudio`) | **v19.7.0**（最近提交 `2026-12-04`） | **MIT** | 仅桌面（Win/macOS/Linux），**无 Android / iOS** | WASAPI 支持独占，Core Audio 可配；无解码器 | 回调带 `PaStreamCallbackTimeInfo`，但接口老旧且缺移动端 | C 库（不覆盖移动端，淘汰） |
| **SDL3 Audio**（已入库 3.4.22） | 3.4.22（已在 `third_party/SDL3`） | **Zlib** | 全平台 | **不支持**独占 `BITPERFECT` 整数直通（SDL3 内部统一走 `SDL_AudioStream` 重采样与混音） | 无 `IAudioClient3` 周期控制，无硬件呈现时间戳；不含 FLAC/MP3 解码 | 复用已入库库（无法满足 Hi-Fi 与低延迟时钟需求，淘汰） |
| **纯自研各平台原生后端** | 自研（C17） | 项目自有（MIT） | Win (WASAPI) + macOS (Core Audio) + Linux (PipeWire/ALSA) + Android (AAudio) | 100% 掌控：WASAPI 独占 + `IAudioClient3`、Core Audio Hog + 采样率切换、ALSA `hw:` + 原生 PipeWire、AAudio 独占 | 100% 掌控全部硬件时钟 API | 预计 ~40–80 KiB（不含解码器），但 4 平台设备热插拔/COM/MMCSS/AUHAL/ALSA 状态机研发与跨平台排障成本高（约 4–6 周） |

### 2. 基础解码器（WAV / FLAC / MP3）对比

| 候选 | 核验版本与维护 | 许可证 | 体积（x64 Release 增量） | 实时与安全态势 |
|---|---|---|---|---|
| **miniaudio 内置解码器**（整合 `dr_wav` / `dr_flac` / `dr_mp3`） | 随 miniaudio 0.11.26 同步（同作者 `mackron/dr_libs`，最近提交 `2026-11-26`） | **Unlicense OR MIT-0** | **+195.5 KiB**（`352.0 - 156.5 KiB`，三格式合计） | 支持自定义读回调、整数 PCM 输出（`S16`/`S24`/`S32`，直接喂给 `BITPERFECT` 直通路径）、无内部线程；手写 C 解析不可信文件存在历史边界风险，**必须**在 Lunivect 外层加文件大小/通道数/采样率/总帧数上限，并为 WAV/FLAC/MP3 配独立 libFuzzer 目标 |
| **独立 `dr_libs`**（`dr_wav.h`/`dr_flac.h`/`dr_mp3.h`） | `mackron/dr_libs` 主干（`2026-11-26`，单头文件分别 369 / 586 / 236 KB） | **Unlicense OR MIT-0** | 与 miniaudio 内置基本一致（~195 KiB） | 仅在选择"纯自研设备后端"时需要单独入库；若采用 miniaudio 则无需重复入库 |
| **libsndfile / libFLAC / mpg123** | 各自独立上游 | LGPL-2.1（libsndfile/mpg123，静态链接不兼容 MIT）；BSD-3（libFLAC） | 明显更大（数百 KiB～>1 MB）且构建复杂 | LGPL 违反 `14-dependencies.md` §2 静态链接规则，不采用 |

---

## 决定（2026-12-09，Claude）

采用**方案 A（`miniaudio 0.11.26` 低层设备层 + 薄平台补丁）**，并附加以下 5 条强制条件：

1. **解码器归 Media，不归 Audio**：按 `docs/multimedia/03-media.md` 与 `T3-MED-01`，解码与元数据属于 Media 模块。
   - Audio 仅编译 `miniaudio` 的低层设备层，编译期必须开启 **`MA_NO_DECODING`**（以及 `MA_NO_ENGINE`、`MA_NO_NODE_GRAPH`、`MA_NO_RESOURCE_MANAGER`、`MA_NO_ENCODING`、`MA_NO_GENERATION`），使只启用 Audio 的应用可直接喂 PCM 播放且无冗余解码体积；
   - WAV / FLAC / MP3 基础解码改用独立的 `dr_wav.h` / `dr_flac.h` / `dr_mp3.h`（`mackron/dr_libs`，Unlicense / MIT-0），封装在 `src/media/` 的内部翻译单元中，两个模块不重复包含解码器；具体 Media 分层由 `ADR-0015` 决定。
2. **`BITPERFECT` 禁止 miniaudio 暗中转换**：设备初始化后，必须核对 `internalFormat`、声道数、采样率与目标流完全一致，且数据转换器处于直通路径；任一项不一致立即返回 `LNV_ERR_UNSUPPORTED`，严禁静默降级。该核对逻辑须使用假设备描述编写单元测试。
3. **平台补丁严格隔离与编译期校验**：硬件时钟时间戳（WASAPI `IAudioClock::GetPosition` / ALSA `snd_pcm_htimestamp` / AAudio `AAudioStream_getTimestamp` / Core Audio `AudioOutputUnit` + `mach_absolute_time`）与 macOS `kAudioDevicePropertyHogMode` 补丁按平台分文件放在 `LnvAudioBackend` SPI 之后；所有读取 `ma_device` 内部句柄字段的位置必须附带编译期断言，升级 miniaudio 时字段布局或名称变更直接触发编译错误。
4. **版本锁定与升级回归**：`miniaudio` 与独立 `dr_libs` 均锁定上游提交哈希与 SHA-256 入库 `third_party/`（经 `deps.py verify` 校验）；每次升级版本必须重跑 Media 解码 fuzz 目标与 `BITPERFECT` 核对单元测试。
5. **退路与技术债**：若某一平台无法通过 `ma_device` 公开句柄补齐独占或硬件时钟缺口，则该平台在 `LnvAudioBackend` SPI 后替换为原生后端（方案 B），公共 `audio.h` API 保持不变；Linux 原生 PipeWire 后端登记为 `TD-018`（`TECH_DEBT.md`）留后续按需补齐。

---

## 方案对比

### 方案 A（已采纳）：`miniaudio 0.11.26` 低层 `ma_device`（`MA_NO_DECODING`）+ 薄平台时钟/独占补充 + Media 侧独立 `dr_libs`

1. **Audio 只用低层设备子集**：编译 `miniaudio.h` 时关闭解码与全部高层引擎（`MA_NO_DECODING`、`MA_NO_ENGINE`、`MA_NO_NODE_GRAPH`、`MA_NO_RESOURCE_MANAGER`、`MA_NO_ENCODING`、`MA_NO_GENERATION`），封装在 `src/audio/` 单个内部翻译单元内（`MA_API static`，参考 `ADR-0011` Wuffs 隔离方式），**不对外导出任何 `ma_*` 符号**；Lunivect 自己实现确定性扁平混音图、SPSC 无锁环、epoch 回收与信号链透明性检查（`02-audio.md` §1、§3、§4）。
2. **用按平台分文件的薄补丁填齐 miniaudio 0.11.26 的两处实测缺口**（约 250–400 行按平台条件编译代码，藏在 `LnvAudioBackend` SPI 后，直接通过 `ma_device` 公开的后端句柄工作并配编译期断言，无需修改 `miniaudio.h` 上游源码）：
   - **硬件时钟时间戳**：WASAPI 经 `pDevice->wasapi.pAudioClientPlayback` 查 `IAudioClock::GetPosition`（QPC 对齐）、ALSA 经 `pDevice->alsa.pPCMPlayback` 查 `snd_pcm_htimestamp`、AAudio 经 `pDevice->aaudio.pStreamPlayback` 查 `AAudioStream_getTimestamp`、Core Audio 经 `AudioOutputUnit` 查设备延迟与 `mach_absolute_time` 映射；
   - **macOS `BITPERFECT` 独占模式**：在开启 `LNV_AUDIO_MODE_BITPERFECT` 时，对 Core Audio 设备额外设置 `kAudioDevicePropertyHogMode`（失败则按 `02-audio.md` §3 返回明确错误，不静默降级）。
3. **保持 `LnvAudioBackend` SPI 抽象**：未来如因原生 PipeWire（`libpipewire`）或某平台补丁受限需要替换某一平台后端，可在不改动公共 `audio.h` 的前提下渐进替换为原生后端。
4. **基础解码归属 Media 模块（独立 `dr_libs`）**：WAV/FLAC/MP3 解码不编入 Audio，而是将 `dr_wav.h` / `dr_flac.h` / `dr_mp3.h`（按 `MIT-0` 登记）隔离在 `src/media/` 内部翻译单元中，外层施加严格输入上限（文件/流读取上限、声道 ≤ 8、采样率 ≤ 384 kHz），并在 CI 接入 `fuzz_media_wav`、`fuzz_media_flac`、`fuzz_media_mp3` 60 s 冒烟；`BITPERFECT` 下解码器直接输出与源文件一致的整数 PCM（S16/S24/S32）送入 Audio 整数直通路径。
5. **严格模块裁剪**：仅当 `LNV_ENABLE_AUDIO=ON` 时编译 `miniaudio.h`；仅当 `LNV_ENABLE_MEDIA=ON` 时编译 `dr_libs`；关闭对应模块后零体积增量、零符号依赖。

### 方案 B（备选 / 单平台退路）：纯自研四平台原生设备后端 + 独立 `dr_libs`

- 优点：零第三方设备层依赖，第一天即可直接写原生 PipeWire 后端并完全掌控 WASAPI/Core Audio 回调原型；
- 缺点：Phase 3 需在四平台上重写全部设备枚举、热插拔通知、COM/MMCSS、Core Audio 格式协商、ALSA/PipeWire 与 AAudio/OpenSL 回退状态机，工期增加约 4–6 周且跨平台边缘缺陷风险显著更高；
- 适用前提：若 Claude 认为通过 `ma_device` 内部字段读取平台句柄属于不可接受的升级耦合风险，则选方案 B（或只在 Windows/macOS 写原生后端，Linux/Android 先用 miniaudio）。

---

## 后果与风险

- **静态链接体积增量（Windows x64 Release，按模块分离）**：
  - **Audio 模块**：`miniaudio 0.11.26` 仅设备层（`MA_NO_DECODING`）实测约 **+156 KiB**（实测 +156.5 KiB）；
  - **Media 模块（基础解码）**：独立 `dr_libs`（`dr_wav`/`dr_flac`/`dr_mp3`）约 **+196 KiB**（由 `miniaudio` 含/不含内置同源解码器差值 352.0 − 156.5 = +195.5 KiB 测得）；
  - 两者合计仍约 +352 KiB（远小于 `14-dependencies.md` 原先估计的 0.5–1 MB），且 Audio 与 Media 之间无重复解码代码。
- 升级 `miniaudio` 版本时，平台补丁处的编译期断言会立即暴露任何 `ma_device` 字段变更，且须重跑 `BITPERFECT` 核对单测与 Media 解码 fuzz；
- Linux 桌面在 `STANDARD` 模式下经 `pipewire-pulse`（PulseAudio 兼容层）工作，在 `BITPERFECT` 模式下走 ALSA `hw:` 直连；原生 PipeWire 后端已记入 `TECH_DEBT.md`（`TD-018`）留后续按需补齐；
- `miniaudio.h` 与独立 `dr_libs` 均未经修改按上游锁定提交 + SHA-256 入库 `third_party/`，受 `deps.py verify` 校验。

## 验证计划（在 `T3-DEP-01` / `T3-AUD-01` / `T3-MED-01` 执行）

1. `deps.py verify` 与 `check_repo.py` 验证上游源码无改动、许可证清单完整、`LNV_ENABLE_AUDIO=OFF` 与 `LNV_ENABLE_MEDIA=OFF` 各自零符号；
2. 假设备描述单元测试验证 `BITPERFECT` 下 `internalFormat` / 声道数 / 采样率 / 直通转换器任一不匹配均返回 `LNV_ERR_UNSUPPORTED`；
3. 虚拟/离线后端与真实设备（WASAPI）验证音频回调零堆分配、零锁、零日志格式化；
4. Media 侧 `fuzz_media_wav` / `fuzz_media_flac` / `fuzz_media_mp3` 通过 CI 60 s 冒烟；
5. 硬件 `BITPERFECT` 回采与时钟精度由负责人在实机验收（`02-audio.md` §10）。

## 核验来源（2026-12-09）

- `mackron/miniaudio`：`0.11.26`（`2026-11-24`），已核对 `LICENSE`（Unlicense / MIT-0）与 `miniaudio.h` 第 3748、6725–6739、7868–8016、21922–24765、28645–28799、35872–36314 行；
- `mackron/dr_libs`：`2026-11-26`，Unlicense / MIT-0；
- `mozilla/cubeb`：`2026-12-08`，已核对 `LICENSE`（ISC）与 `include/cubeb/cubeb.h`；
- `thestk/rtaudio`：`6.0.1`（`2026-12-02`），已核对 `LICENSE`（MIT-like）；
- `PortAudio/portaudio`：`v19.7.0`（`2026-12-04`），MIT。
