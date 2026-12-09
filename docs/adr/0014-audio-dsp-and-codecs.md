# ADR-0014: Audio DSP（变速变调 / FFT）与扩展音频编解码选型

- 状态：**Proposed**（2026-12-09，待 Claude 审定；**获批前不入库任何第三方源码**）
- 日期：2026-12-09
- 提出：Neon（T3-ADR-02，Phase 3 准备）
- 关联：`ADR-0013`（Audio 设备后端与基础 WAV/FLAC/MP3 解码）、`docs/multimedia/02-audio.md` §6–§7、`docs/architecture/14-dependencies.md`、`docs/tasks/phase3-taskbook.md`（T3-DEP-01、T3-AUD-02）

---

## 背景

在 `ADR-0013` 覆盖设备输出与基础 WAV/FLAC/MP3 解码之后，Phase 3 的 `T3-AUD-02`（DSP 与音频分析）及播放器扩展格式支持还需要决定三组依赖边界：

1. **独立变速变调（Time-stretch & Pitch-shift）**：`CREATIVE` 模式下支持 `0.5×–2.0×` 变速与 `±12` 半音独立变调，且要求音频回调内零堆分配、上报固有延迟给内容时钟（`02-audio.md` §6、§10）；
2. **FFT**：用于实时频谱可视化（工作线程 512–16384 点，60–240 Hz）与自研 BPM 节拍检测（不使用 GPL 的 `aubio`）；
3. **扩展音频编解码（Ogg Vorbis、Opus、AAC、ALAC）**：在基础 WAV/FLAC/MP3 之外，哪些格式适合以宽松许可证静态编入 Audio/Media，哪些应交由平台媒体框架或可选动态 FFmpeg。

注意：本 ADR 仅针对**独立变速变调、FFT 与扩展编解码**；音量平滑、10 段双二阶 EQ、前视限幅器、峰值金字塔波形与 BPM 检测均按 `02-audio.md` §6 **纯 C17 自研**，不引入第三方库。

---

## 候选实地核查（2026-12-09）

以下全部版本号、提交日期、许可证文本均于 2026-12-09 通过 GitHub API 与下载候选源码至临时目录核验（**未入库**）；静态体积与 2048 点实数 FFT 耗时使用本机 MSVC 19.44 `/O2 /MD /GL /LTCG /OPT:REF /OPT:ICF`（Windows x64 Release）实测，三组 FFT 候选输出校验和逐位一致（`acc=35000.00`）。

### 1. 独立变速变调候选对比

| 候选 | 核验版本与近一年维护 | 许可证（SPDX，已读原文） | 实时安全与固有延迟 | 体积（x64 静态增量） | 评估结论 |
|---|---|---|---|---|---|
| **Signalsmith Stretch**（`Signalsmith-Audio/signalsmith-stretch` + `signalsmith-linear`） | **1.4.0**（最近提交 `2026-10-22`：更新 `signalsmith-linear` 至 `0.6.4`，近一年持续维护） | **MIT**（`signalsmith-stretch/LICENSE.txt` 与 `signalsmith-linear/LICENSE.txt` 均为标准 MIT） | 源码核验：所有 `std::vector::resize()` 仅出现在 `configure()` / `presetDefault()` / `presetCheaper()` / `seek()`（非实时配置期）；**`process()` 路径严格零堆分配**；提供精确 `inputLatency()` / `outputLatency()` 供内容时钟补偿 | 实测：**+69.5 KiB**（71,168 B，含 `signalsmith-linear` STFT/FFT；仅 3 个纯头文件，共 105 KB 源码，C++11） | **首选**：体积极小、MIT 静态链接零负担、实时安全、延迟精确可查 |
| **自研 WSOLA / Phase Vocoder** | 自研（C17） | 项目自有（MIT） | 完全掌控，但多声道瞬态保持、相位锁定与共振峰保留调优周期长且音乐音质明显弱于成熟频域拉伸 | 极小 | **备选（不推荐首期）**：作为 `LNV_AUDIO_STRETCH=OFF` 的裁剪能力无需自研低质替代 |
| **SoundTouch** | 成熟库 | **LGPL-2.1** | — | — | **淘汰**：`14-dependencies.md` §2 禁止静态链接 LGPL，且音质不如频域拉伸 |
| **Rubber Band** | 成熟库 | **GPL-2.0+**（或商业许可） | — | — | **硬淘汰**：违反 `AGENTS.md` §2（禁止 GPL/AGPL） |

### 2. FFT 候选对比（实测体积与 2048 点实数 FFT 吞吐）

| 候选 | 核验版本与近一年维护 | 许可证（SPDX，已读原文） | 文件规模与语言 | 实测 x64 静态增量 | 实测 2048 点实数 FFT（10,000 次均值） | 实时零分配与 SIMD |
|---|---|---|---|---|---|---|
| **PFFFT**（`marton78/pffft`） | **v1.3.2**（`2026-11-29` 发布，主干最近提交 `2026-12-08`） | **UCAR BSD 类**（已读 `LICENSE.txt`：`LicenseRef-PFFFT`，须保留版权声明与不得用 NCAR/UCAR 名义背书） | `src/` + `include/` 共 **36 个文件**（C，含多架构 SIMD 头文件，静态链接需定义 `PFFFT_STATIC_DEFINE`） | **+20.5 KiB**（20,992 B） | **1.25 µs/FFT**（5.1× 快于 KISS，8.1× 快于 Signalsmith） | 预分配 `PFFFT_Setup` 与调用方 `work` 缓冲，变换零分配；支持 x86 SSE、ARM64 NEON、WASM SIMD |
| **KISS FFT**（`mborgerding/kissfft`） | **131.2.0**（最近提交 `2026-11-18`，含统一 `KISS_FFT_MALLOC/FREE` 路由修复） | **BSD-3-Clause**（已读 `COPYING`，标准 SPDX） | 仅 **4 个 C 文件 + 2 个内部头**（共 ~26 KB，纯 C99，零外部依赖） | **+8.0 KiB**（8,192 B） | **6.38 µs/FFT**（60 Hz 频谱占单核 **0.038% CPU**） | `kiss_fftr_alloc` 一次性分配（可接入 `LnvAllocator`），`kiss_fftr()` 零分配；纯标量 C |
| **`signalsmith-linear/fft.h`**（随 Signalsmith Stretch 共用） | `0.6.4`（随 `signalsmith-stretch 1.4.0` 同步，`2026-10-22`） | **MIT**（已读 `LICENSE.txt`，标准 SPDX） | **1 个头文件**（45 KB，C++11；若采纳 Signalsmith Stretch 则**零新增依赖**） | 独立 **+9.0 KiB**（9,216 B）；与 Stretch 同编时近 **0–2 KiB** 增量 | **10.18 µs/FFT**（60 Hz 频谱占单核 **0.061% CPU**） | 构造期预分配，后续 `fft()` 零分配；C++ 模板（无手工 SIMD，依赖编译器自动向量化） |
| **pocketfft**（`mreineck/pocketfft`） | `cpp` 分支最近提交 `2026-12-01`（新增 `POCKETFFT_NO_EXCEPTIONS`） | **BSD-3-Clause** | C++ 单头文件（~105 KB，无发布标签） | 未编测 | — | 强项在任意尺寸多维变换，音频 2 的幂次一维 FFT 场景无优势 |

> **速度视角说明**：在 `02-audio.md` §6 中，频谱 FFT 运行在非实时工作线程（60–240 Hz × 512–16384 点），BPM 检测为离线/后台分析。即便是 16,384 点、`10 µs` 级标量 FFT（推算 ~95 µs）也远小于 16.6 ms 帧间隔（< 0.6% 单核）；而若未来 Phase 4+ 引入**音频线程实时卷积混响 / 多通道 STFT**，`PFFFT` 的 SSE/NEON SIMD（1.25 µs）会提供 5×–8× 的实时余量。

### 3. 扩展音频编解码候选对比（Ogg Vorbis / Opus / AAC / ALAC）

| 格式与候选 | 核验版本与近一年维护 | 许可证（SPDX，已读原文） | 专利 / 安全与维护态势 | 评估结论 |
|---|---|---|---|---|
| **Opus**：`xiph/opus`（+ `xiph/ogg`） | `opus` 标签 **v1.6.1**（`2026-12-08`，最新 Release `v1.5.2`）；`ogg` **v1.3.6**（最近提交 `2026-03-03`，修 `ogg_stream_iovecin` 溢出） | **BSD-3-Clause**（`opus/COPYING` 附 Xiph/Microsoft/Broadcom 免版税专利许可） | 高度活跃维护、IETF RFC 6716 标准、免版税、跨全平台一致 | **推荐（可选编译开关）**：作为无版税高音质有损格式静态编入（默认或随 `LNV_AUDIO_CODEC_OPUS` 开启），配 `fuzz_audio_opus` |
| **Ogg Vorbis**：`xiph/vorbis`（+ `xiph/ogg`） | `vorbis` **v1.3.7** + 主干持续安全修复（最近 `2026-08-04`：`Fix use-after-free in ov_pcm_page_seek`） | **BSD-3-Clause**（已读 `vorbis/COPYING`） | 免版税、与 `libopus` 共享 `libogg` 容器层；主干仍有 UAF 等安全修复，建议锁定含最新安全修复的提交并配 `fuzz_audio_vorbis` | **推荐（可选编译开关）**：优于 `stb_vorbis`（见下） |
| **Ogg Vorbis（备选）**：`stb_vorbis.c`（`nothings/stb`） | 无版本标签，仓库近期只更新 `stb_image*` | MIT OR Public Domain | 单文件 ~160 KB 集成简单，但历史上有较多畸形输入越界/内存问题且缺乏上游安全维护，不符合 `01-threat-model.md` | **不推荐**：同 `ADR-0011` 放弃 `stb_image` 的安全原则 |
| **ALAC**：`macosforge/alac` | **最近代码提交 `2012-12-12`，最近仓库提交 `2016-05-11`，最后 push `2020-07-29`（已停更 > 6 年）** | Apache-2.0（已读 `LICENSE`） | **无安全维护**，直接解析不可信 MP4/M4A 音频帧存在长期漏洞维护负担 | **不入库自维护源码**：交由平台媒体框架（macOS/iOS AudioToolbox 原生支持、Windows Media Foundation / 可选动态 FFmpeg） |
| **AAC**：平台框架 / 可选 FFmpeg | Windows Media Foundation / macOS AudioToolbox / Android MediaCodec / Linux 可选动态 FFmpeg（LGPL-2.1+） | 平台系统组件 / LGPL 动态链接 | 遵循 `14-dependencies.md` §3 与需求审查 R-14：**Lunivect 默认不分发 AAC 编解码实现**，不触碰专利边界 | **仅走平台解码或可选动态 FFmpeg**（具体封装见后续 `ADR-0015` Media 音频解码与元数据） |

---

## 推荐方案（待 Claude 决定）

### 1. 独立变速变调：采纳 **Signalsmith Stretch 1.4.0**（MIT）

- 与 `signalsmith-linear`（`0.6.4`，MIT）按上游锁定提交 + SHA-256 入库 `third_party/signalsmith-stretch/`（总计 3 个纯头文件，~105 KB 源码，实测静态增量 **+69.5 KiB**）；
- 全部封装在 `src/audio/` 单个内部 C++17 翻译单元（与 HarfBuzz/VMA 隔离策略一致），**对外暴露纯 C17 API，不导出任何 C++ 符号**；
- 提供 CMake 开关 `LNV_AUDIO_STRETCH`（默认随 `LNV_ENABLE_AUDIO` 开启；关闭时 `lnv_audio_stream_set_pitch`/`set_tempo` 返回 `LNV_ERR_UNSUPPORTED`，零代码编入）；
- 所有缓冲配置在流打开/参数初始化的非实时线程完成，音频回调仅调用零分配的 `process()`，并将 `inputLatency() + outputLatency()` 上报内容时钟。

### 2. FFT：提供三项实测方案供 Claude 择一

- **方案 2A（推荐）：`KISS FFT 131.2.0`（BSD-3-Clause）**
  - 仅 4 个纯 C 文件、实测 **+8.0 KiB**、**6.38 µs / 2048 点 FFT**（60 Hz 频谱仅占单核 0.038%）；
  - 纯 C99、标准 SPDX `BSD-3-Clause`、支持自定义分配器宏（直接挂接 `LnvAllocator`），且**不耦合 C++11 的 Signalsmith Stretch**（即使关闭 `LNV_AUDIO_STRETCH`，频谱与 BPM 仍可用）。
- **方案 2B（高性能 SIMD 备选）：`PFFFT v1.3.2`（`LicenseRef-PFFFT`）**
  - 实测 **+20.5 KiB**、**1.25 µs / 2048 点 FFT**（SSE/NEON SIMD，5.1× 快于 KISS FFT）；
  - 代价是 `third_party/pffft/` 需收录 36 个源文件与非标准 SPDX 的 `LicenseRef-PFFFT`（UCAR 声明）；若计划在 Phase 4 之前引入实时卷积混响，选 2B 更省事。
- **方案 2C（零额外依赖备选）：直接复用 `signalsmith-linear/fft.h`（MIT）**
  - 与 Signalsmith Stretch 共享同一套头文件与 MIT 许可，实测增量 ~0–2 KiB、**10.18 µs / 2048 点 FFT**（60 Hz 占单核 0.061%）；
  - 唯一约束：关闭 `LNV_AUDIO_STRETCH` 时仍需编译该 45 KB C++ 头文件。

### 3. 扩展音频编解码：分两层处理

- **第 1 层（免版税开源静态可选，随 `T3-DEP-01` 或 `T3-MED-01` 接入）**：
  - `xiph/ogg`（v1.3.6，BSD-3-Clause）+ `xiph/opus`（v1.6.1，BSD-3-Clause + 免版税专利许可）+ `xiph/vorbis`（主干含 `2026-08-04` UAF 修复，BSD-3-Clause），受 CMake 开关 `LNV_AUDIO_CODEC_VORBIS` / `LNV_AUDIO_CODEC_OPUS` 控制（随 `LNV_ENABLE_MEDIA` 或 `LNV_ENABLE_AUDIO` 按需开启）；全部解码器外层加尺寸/通道/采样率上限并配 `fuzz_audio_ogg_vorbis`、`fuzz_audio_ogg_opus`。
- **第 2 层（专利或停更格式，不入库源码）**：
  - **AAC 与 ALAC** 不入库任何第三方解码源码（不采用停更 6 年以上的 `macosforge/alac`），由 `Media` 模块通过平台原生解码框架（Windows Media Foundation / macOS AudioToolbox / Android MediaCodec）或可选动态链接 FFmpeg（LGPL-2.1+，按 `ADR-0008` 与后续 `ADR-0015`）提供。

---

## 后果与风险

- **体积可控**：基础 Audio（`ADR-0013` +352 KiB）+ Signalsmith Stretch（+69.5 KiB）+ KISS FFT（+8.0 KiB）总计约 **+430 KiB**（Windows x64 Release），关闭 `LNV_ENABLE_AUDIO` 后仍为零增量；
- **内部 C++ TU 边界**：引入 Signalsmith Stretch 会在 `src/audio/` 增加 1 个内部 C++17 翻译单元（与现有 `src/text/` 的 HarfBuzz、`src/gpu/` 的 VMA 一致），公共头文件与 ABI 保持 100% C17/C++17 兼容；
- **安全与升级**：`libvorbis` / `libogg` / `libopus` 均面向不可信输入，须通过 `deps.py verify` 锁定版本与哈希、在 CI 运行 60 s libFuzzer 冒烟，并遵守 `14-dependencies.md` §2 的 7 日安全更新响应原则；
- **ALAC 在无 FFmpeg 的 Linux 桌面**：由于不入库 `macosforge/alac`，Linux 桌面未启用可选动态 FFmpeg 时播放 ALAC 将返回 `LNV_ERR_UNSUPPORTED`（如实登记至 `docs/status/feature-matrix.md`）。

## 验证计划（ADR 获批后在 `T3-DEP-01` / `T3-AUD-02` / `T3-MED-01` 执行）

1. `deps.py verify`、`check_repo.py` 与 `THIRD_PARTY_NOTICES.txt` 自动生成核对全部许可证与哈希；
2. 实时探针测试验证 Signalsmith Stretch `process()` 在 0.5×–2.0× 变速与 ±12 半音变调下零堆分配，且内容时钟误差 < 10 ms；
3. FFT 频谱与窗口函数（Hann / Blackman-Harris）单测验证正弦波峰值 bin 与能量守恒；
4. `fuzz_audio_ogg_vorbis`、`fuzz_audio_ogg_opus` 通过 CI 60 s 冒烟；
5. 变速变调主观盲听由负责人在实机完成（`phase3-taskbook.md` §5）。

## 核验来源（2026-12-09）

- `Signalsmith-Audio/signalsmith-stretch`：`1.4.0`（`2026-10-22`），已读 `LICENSE.txt`（MIT）与 `signalsmith-stretch.h`、`signalsmith-linear/{stft.h,fft.h,LICENSE.txt}`；
- `marton78/pffft`：`v1.3.2`（`2026-11-29` / 主干 `2026-12-08`），已读 `LICENSE.txt`（UCAR BSD 类 `LicenseRef-PFFFT`）并完成 MSVC x64 Release 实测；
- `mborgerding/kissfft`：`131.2.0`（主干 `2026-11-18`），已读 `COPYING`（BSD-3-Clause）并完成 MSVC x64 Release 实测；
- `mreineck/pocketfft`：主干 `2026-12-01`，BSD-3-Clause；
- `xiph/opus`：`v1.6.1`（`2026-12-08`），已读 `COPYING`（BSD-3-Clause + 免版税专利许可）；
- `xiph/vorbis`：`v1.3.7` + 主干 `2026-08-04`（含 UAF 修复），已读 `COPYING`（BSD-3-Clause）；
- `xiph/ogg`：`v1.3.6` + 主干 `2026-03-03`，BSD-3-Clause；
- `macosforge/alac`：最近代码提交 `2012-12-12`、最后 push `2020-07-29`，已读 `LICENSE`（Apache-2.0，因长期停更不采用）。
