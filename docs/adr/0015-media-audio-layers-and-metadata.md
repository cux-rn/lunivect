# ADR-0015: Media 音频解码分层、自研元数据解析器、输入上限与零链接验证

- 状态：**Accepted**（2026-12-09，Claude；按 PR #105 全部 12 条审查意见定稿；源码入库在 `T3-DEP-01` 按本 ADR 执行）
- 日期：2026-12-09
- 提出：Neon（T3-ADR-03，Phase 3 准备）
- 审定：Claude（2026-12-09）
- 关联：`ADR-0008`（Media 后端原则）、`ADR-0013`（Accepted，基础解码归属 Media）、`ADR-0014`（Accepted，扩展编解码归属 Media）、`docs/multimedia/03-media.md`、`docs/architecture/07-memory-and-lifetime.md` §6、`docs/architecture/14-dependencies.md`、`docs/tasks/phase3-taskbook.md`（T3-DEP-01、T3-MED-01）

---

## 背景

`ADR-0013` 与 `ADR-0014` 已将全部音频解码与标签/封面提取划归可选的 **Media** 模块（`LNV_ENABLE_MEDIA`，默认可关），使 `Audio` 模块保持纯粹的设备输出、时钟与 DSP（不链接任何解码库）。

在起草 `RFC-0013`（Media 音频解码与元数据 API）及执行 `T3-DEP-01` / `T3-MED-01` 前，需在本 ADR 中定清四件事：

1. **四层音频解码后端边界**：`dr_libs`（WAV/FLAC/MP3）、`xiph`（Ogg/Opus/Vorbis）、平台原生解码器（AAC/ALAC）、未来可选动态 FFmpeg（LGPL-2.1+）各自的职责、平台 API、运行时探测与路由顺序；
2. **元数据解析器的自研范围**：哪些标签与容器原子由纯 C17 自研只读解析器覆盖、CJK 旧式 8 位编码与串接 Ogg 的处理规则、哪些明确不做；
3. **不可信输入的强制尺寸上限与确定性行为**：将音频流参数失败与元数据单项跳过彻底分离、区分保留字节与读取字节、保留 RF64 > 4 GiB 流式支持，并配全套 fuzz 目标；
4. **关闭 `LNV_ENABLE_MEDIA=OFF` 时零链接的自动化验证方法**：在独立的 `LNV_ENABLE_MEDIA=OFF` 构建目录与三桌面 CI 任务中，结合链接器 map 文件与动态导入检查，彻底验证静态编入与动态依赖均零泄漏。

---

## 决定（2026-12-09，Claude 审定）

### 一、Media 音频解码四层边界

所有解码器统一挂在 `src/media/` 内部 `LnvMediaAudioDecoderVtbl` SPI 后，输入一律通过 `LnvMediaReader`（封装 `LnvFileSystem`、内存只读视图或调用方自定义读回调），**不直接调用 `fopen` 或平台路径 API**。

| 层级 | 后端 / 依赖 | 覆盖格式与输出能力 | CMake 开关（裁剪） | 符号、API 级别与许可隔离 |
|---|---|---|---|---|
| **Layer 1（内置基础）** | 独立 **`dr_libs`**（`dr_wav.h`、`dr_flac.h`、`dr_mp3.h`，`ADR-0013`） | WAV（PCM S16/S24/S32、IEEE float、**RF64 > 4 GiB**）、FLAC（整数 S16/S24/S32 直通支持 `BITPERFECT`）、MP3（MPEG-1/2 Layer III） | 随 `LNV_ENABLE_MEDIA=ON` 默认开启（实测约 +196 KiB） | 封装在 `src/media/` 内部 TU（`DRWAV_API static` 等），**零 `dr*` 符号导出**；Unlicense / MIT-0 |
| **Layer 2（可选免版税扩展）** | **`xiph`**（`libogg` v1.3.6 + `libopus` v1.6.1 + `libvorbis` 含 `2026-08-04` UAF 修复 `1b75110b5a`，`ADR-0014`） | Ogg Opus（`.opus`/`.ogg`，48 kHz 固定标准输出含 pre-skip 裁剪）、Ogg Vorbis（`.ogg`/`.oga`） | **`LNV_MEDIA_CODEC_OPUS`**（默认 ON）、**`LNV_MEDIA_CODEC_VORBIS`**（默认 ON）；仅在 `LNV_ENABLE_MEDIA=ON` 时生效 | 静态编入 `src/media/` 私有对象，符号隐藏（`C/CXX_VISIBILITY_PRESET hidden`），不向 `Lunivect` 公共 ABI 导出任何 `ogg_`/`opus_`/`vorbis_` 符号；BSD-3-Clause |
| **Layer 3（平台原生框架）** | **Windows**：Media Foundation（`IMFSourceReader`）；<br>**macOS / iOS**：AudioToolbox（先 `AudioFileOpenWithCallbacks`（`AudioFile.h`），再 `ExtAudioFileWrapAudioFileID` 接入 `LnvMediaReader`）；<br>**Android NDK**（项目最低 API 26，见 `CMakePresets.json`）：<br>· **API 28+**：`AMediaDataSource` + `AMediaExtractor_setDataSourceCustom` + `AMediaCodec`（支持任意自定义 `LnvMediaReader`）；<br>· **API 26–27**：仅使用 `AMediaExtractor_setDataSourceFd`（仅支持可提供真实 fd 的 reader，如普通文件或 `AAsset_openFileDescriptor64` 打开的未压缩 asset；其他非 fd reader 返回 `LNV_ERR_UNSUPPORTED`） | **AAC**（M4A/MP4/ADTS）、**ALAC**（M4A/MP4，AudioToolbox 与 MF 原生支持无损整数输出），以及当前系统运行时实测支持的其他音频封装 | **`LNV_MEDIA_PLATFORM`**（默认随 `LNV_ENABLE_MEDIA=ON` 在 Win/macOS/Android 开启；Linux 上为无操作） | Windows 采用运行时延迟加载（`LoadLibraryW` 加载 `mfplat.dll` / `mfreadwrite.dll`），避免冷启动拖累及 Windows N 版缺失 Media Feature Pack 时崩溃；**Layer 3 支持哪些格式一律通过运行时探测得出，绝不写死静态能力表**；不分发任何专利编解码源码，也不入库停更 > 6 年的 `macosforge/alac` |
| **Layer 4（未来可选动态 FFmpeg）** | 运行时动态加载用户提供的 **FFmpeg LGPL-2.1+** 共享库（`libavformat`、`libavcodec`、`libavutil`、`libswresample`），**留待 Phase 4–5 实现** | 其余容器与编解码器（含 Linux 桌面上的 AAC/ALAC/APE/WavPack 等） | **Phase 3 不新增空转的 `LNV_MEDIA_FFMPEG` CMake 开关**（遵守 `AGENTS.md` §2 第 1 条禁伪实现；若后续提前引入占位选项，开启时必须在 CMake configure 阶段直接 `FATAL_ERROR` 提示尚未实现）；已在 `docs/status/feature-matrix.md` 登记为 `not started` | 未来实现时严禁静态链接，按 `ADR-0008` 与 `14-dependencies.md` §2 经 `dlopen`/`LoadLibrary` 按 ABI 版本加载 |

#### 解码器路由与运行时能力探测规则

1. **魔数嗅探优先，不信任扩展名**：打开音频源时先读取前 ≤ 64 KiB 探测容器魔数（`RIFF`/`RF64`、`fLaC`、`OggS` + `OpusHead`/`\x01vorbis`、`ID3`/MP3 帧同步、`ftyp` MP4/M4A），忽略不可信文件扩展名。
2. **确定性路由顺序**：`Layer 1 (dr_libs)` → `Layer 2 (xiph)` → `Layer 3 (平台框架)`（→ 未来 Phase 4–5 的 `Layer 4 (可选动态 FFmpeg)`）。
   - **理由**：Layer 1/2 在 Windows、macOS、Linux、Android 四平台行为逐样本一致、便于精确控制 `BITPERFECT` 整数输出、且可全量接入 CI libFuzzer；只有 Layer 1/2 未覆盖的格式（如 AAC/ALAC）才落到 Layer 3。
3. **运行时探测与能力报告**：`lnv_media_audio_caps()` 必须报告**运行时实际探测到的结果**，不能写死成编译期常量表：
   - Windows：检测 `mfplat.dll`/`mfreadwrite.dll` 是否加载成功及对应 MFT 解码器是否可用（Windows N 版未装 Media Feature Pack 时如实报告 Layer 3 AAC/ALAC 不可用）；
   - Android：按实际运行设备 API 级别（26–27 仅 fd / 28+ 自定义数据源）与设备 `AMediaCodec` 对各 MIME 的支持情况如实报告；
   - macOS：按 AudioToolbox 实际查询结果报告。
4. **Linux 桌面无 FFmpeg 时的 AAC/ALAC**：返回 `LNV_ERR_UNSUPPORTED` 并写明原因，不伪实现、不静默失败，已登记至 `docs/status/feature-matrix.md`。

---

### 二、自研 C17 元数据解析器范围

#### 为什么不引入 TagLib 等第三方标签库
- **TagLib** 为 LGPL-2.1 / MPL-1.1 双许可、C++ 大库（静态约 1–2 MB）且历史上有较多畸形标签越界/拒绝服务问题；
- Phase 3 播放器（`apps/player-demo` 与 Opus）仅需**只读**提取曲库展示与播放控制所需字段（标题、艺人、专辑、专辑艺人、音轨号/总轨、碟号/总碟、年份、流派、注释、时长、采样率/位深/声道/码率、ReplayGain 轨道与专辑增益/峰值、内嵌封面原始字节与 MIME），纯 C17 边界安全切片解析器仅约 1,200–1,800 行，零额外依赖、全部经 `LnvArena` 分配、100% 接入 libFuzzer。

#### 覆盖范围与明确规则

| 格式 | 解析范围（只读） | 编码 / 时长特殊规则与明确非目标 |
|---|---|---|
| **ID3v2（2.2 / 2.3 / 2.4）**（MP3 文件头、WAV `ID3 ` 块） | Header + synchsafe 尺寸（含 v2.3/v2.4 帧头差异处理与 unsynchronisation 标志解包）；文本帧 `TIT2`/`TPE1`/`TALB`/`TPE2`/`TRCK`/`TPOS`/`TDRC`/`TYER`/`TCON`/`COMM`/`TXXX`（`REPLAYGAIN_*`）；UTF-16 BOM/BE 与 UTF-8 → 合法 UTF-8（非法字节替换 `U+FFFD`）；`APIC` 封面原始字节 + MIME + 图片类型 | **CJK 旧式 8 位编码规则**：对声明编码为 `0`（ISO-8859-1）的 ID3v2 文本帧以及 ID3v1（文件尾 128 B，仅无 ID3v2 时回退）字段，除按 Latin-1 转成合法 UTF-8 外，**同时保留原始字节并置"旧式 8 位编码"标志**，由应用（如 Opus）按用户选择的代码页（GBK / Shift-JIS / Big5 等）解码；Media 本身不内置 GBK/Shift-JIS 码表（具体 C 字段在 `RFC-0013` 定义）。**超长标签跳过**：ID3v2 规范最大支持 256 MiB 标签；若标签超过解析上限，仍须按标签头声明大小跳至音频数据开头，保证音频照常播放。<br>**非目标**：不做写回；安全跳过 zlib 压缩帧与加密帧 |
| **FLAC 元数据块** | `STREAMINFO`（采样率、声道、位深、总采样数、MD5）；`VORBIS_COMMENT`（不区分大小写键：`TITLE`/`ARTIST`/`ALBUM`/`ALBUMARTIST`/`TRACKNUMBER`/`TRACKTOTAL`/`DISCNUMBER`/`DISCTOTAL`/`DATE`/`GENRE`/`COMMENT`/`REPLAYGAIN_*`）；`METADATA_BLOCK_PICTURE`（封面类型、MIME、原始字节） | **非目标**：不做标签写回；跳过 `SEEKTABLE`/`CUESHEET`/`APPLICATION`（`SEEKTABLE` 交由 `dr_flac` 内部处理） |
| **Ogg 标签**（Ogg Vorbis / Ogg Opus） | 读取前若干 Ogg 页拼装注释包（受单包与页数上限约束）：Vorbis 注释头（`\x03vorbis`）与 `OpusHead`（声道、`pre-skip`、`output gain`）/ `OpusTags`（含 `R128_TRACK_GAIN`/`R128_ALBUM_GAIN` 与 `METADATA_BLOCK_PICTURE` Base64 解码） | **串接 Ogg 与 Opus pre-skip 规则**（具体 API 写入 `RFC-0013`）：可随机访问源通过读取末段找末页 `granulepos` 估算时长时，必须核对末页逻辑流序列号（serial）与首段一致；**一旦检测到串接 Ogg 流（chained Ogg，多个逻辑流首尾相连），时长一律报告为未知（`0`）**，避免仅反映最后一段的错误时长；计算 **Opus 时长时必须减去 `OpusHead.pre_skip`**。不可 Seek 流式源报告未知时长 `0` |
| **MP4 / M4A atoms** | 严格树遍历 `ftyp` → `moov`（含 32-bit 与 64-bit `largesize` box，拒绝 `size < header` 或越界回环）：`mvhd` / 首个音频 `trak` (`mdhd` / `stsd`) 提取时长与音频参数；`udta` → `meta`（含 4 字节 version/flags）→ `ilst` 提取 `©nam`/`©ART`/`©alb`/`aART`/`trkn`/`disk`/`©day`/`©gen`/`©cmt`/`----`（freeform ReplayGain）与 `covr` 封面（PNG/JPEG 类型标志） | **非目标**：不做加密 DRM（`sinf`/`encv`/`enca`）；不做 MP4 写回；不解析视频轨道细节（留待 Phase 4–5 视频） |

#### 封面图解码边界（保持模块依赖洁净）
- 元数据解析器**只提取并校验**封面的原始字节（验证 PNG/JPEG 魔数）与 MIME 类型，**不让 `Media` 强依赖 `Image` 模块**；应用或 UI 拿到封面字节后，可按需送入 `Image` 模块（Wuffs，已内置像素上限保护）解码为 GPU 纹理。

---

### 三、不可信输入的强制尺寸上限与确定性行为（安全门禁）

遵循 `07-memory-and-lifetime.md` §6 与 `AGENTS.md` §4，所有解码与元数据解析器在进入任何分配或第三方解码调用前，必须校验以下硬上限（调用方可通过配置结构体**调低**，但**不可超过硬上限**）。每一项严格规定**唯一确定的结果**，并分为两类：

1. **音频流参数与缓冲类**：直接决定能否合法、安全解码，超限或损坏时打开失败并返回下表唯一的错误码；**流式源不设 4 GiB 大小上限**（保留对 RF64 > 4 GiB 文件的支持，流式解码不按文件大小分配，由帧数上限与溢出检查保护运算）；仅限制内存源及解析器内部缓冲。
2. **元数据类**：某一项超限时**仅跳过该项（或停止继续追加后续项）**，在元数据结果中**置截断标志（`truncated = true`）**，元数据读取调用仍返回 **`LNV_OK`**，既不阻断音频本体播放，也不丢弃已合法解析的其余字段。同时明确区分**保留字节**（分配进结果对象的字节）与**读取字节**（对可 seek 源，跳过不需要或超大的帧/box 直接 seek，不计入读取字节）。

| 类别 | 项目 | 默认 / 硬上限 | 唯一确定的超限 / 异常行为 |
|---|---|---|---|
| **输入源** | 流式源逻辑大小（文件 / 自定义 `LnvMediaReader`） | **无 4 GiB 上限**（支持 RF64 > 4 GiB） | 仅受下方总帧数上限与 64 位溢出检查约束 |
| **输入源** | 内存只读源封装（`memory reader`） | **≤ 1 GiB**（`1ULL << 30`） | 创建内存源失败，返回 **`LNV_ERR_LIMIT_EXCEEDED`** |
| **音频流参数** | 声道数为 0 或采样率为 0 | `channels == 0` 或 `sample_rate == 0` | 判定文件损坏，打开失败返回 **`LNV_ERR_INVALID_DATA`** |
| **音频流参数** | 声道数超过支持范围 | `> 8`（最高支持 7.1） | 合法但超出支持范围，打开失败返回 **`LNV_ERR_UNSUPPORTED`** |
| **音频流参数** | 采样率超出支持范围 | `< 8,000 Hz` 或 `> 384,000 Hz` | 合法但超出支持范围，打开失败返回 **`LNV_ERR_UNSUPPORTED`** |
| **音频流参数** | 声明的总采样帧数或字节计算溢出 | **≤ 33,177,600,000 帧**（24 小时 @ 384 kHz） | 打开失败返回 **`LNV_ERR_LIMIT_EXCEEDED`** |
| **音频解码** | 单次 `read_frames` 请求帧数 | **≤ 65,536 帧** | 拉取式短读：自动钳位为最多读取并输出 **65,536 帧**，返回 **`LNV_OK`**（不报错） |
| **元数据 · 保留字节** | 单条文本标签值长度（UTF-8） | **≤ 64 KiB** | 跳过该文本项，置 `truncated = true`，整体返回 **`LNV_OK`** |
| **元数据 · 保留字节** | 单文件文本标签总保留字节 / 总条目数 | 总文本 **≤ 1 MiB**；总条目 **≤ 1,024 条** | 停止继续追加文本项，置 `truncated = true`，整体返回 **`LNV_OK`** |
| **元数据 · 保留字节** | 单张内嵌封面原始字节 / Base64 文本 | 单张 **≤ 16 MiB** 原始字节 / **≤ 22 MiB** Base64（解码前校验） | 跳过该封面（可 seek 源直接 seek 跳过，不计入读取字节），置 `truncated = true`，整体返回 **`LNV_OK`** |
| **元数据 · 保留字节** | 单文件内嵌封面总保留字节 / 总张数 | 封面合计 **≤ 32 MiB**；最多 **≤ 8 张** | 跳过超出封面，置 `truncated = true`，整体返回 **`LNV_OK`** |
| **元数据 · 读取字节与结构** | 不可 seek 源元数据顺序读取字节 | 顺序读取 **≤ 16 MiB**（可 seek 源经 seek 跳过的帧/box 不计入） | 停止扫描剩余元数据，置 `truncated = true`，整体返回 **`LNV_OK`** |
| **元数据 · 超大 ID3v2** | ID3v2 标签头声明尺寸 | 协议最大 **256 MiB**（28-bit synchsafe） | 超过解析上限时置 `truncated = true`、返回 **`LNV_OK`**，并按标签头声明尺寸 seek/跳过至音频帧起点使音频照常播放 |
| **元数据 · 容器结构** | MP4 box / ID3 / FLAC 嵌套深度与同级扫描数 | 深度 **≤ 16 层**；单文件扫描 box/块数 **≤ 4,096 个** | 停止当前分支/元数据扫描，置 `truncated = true`，整体返回 **`LNV_OK`**（音频解封装仍按流头独立判定） |
| **元数据 · Ogg 同步** | 单包（packet）最大缓冲字节与头部标签页数 | 单包 **≤ 1 MiB**；头部标签最多扫描 **≤ 64 页** | 停止标签扫描，置 `truncated = true`，整体返回 **`LNV_OK`** |

#### Fuzz 目标清单（全部接入 CI 60 s 冒烟）
- 解码器（5 个）：`fuzz_media_wav`、`fuzz_media_flac`、`fuzz_media_mp3`、`fuzz_media_ogg_opus`、`fuzz_media_ogg_vorbis`；
- 自研元数据解析器（4 个）：`fuzz_media_meta_id3`、`fuzz_media_meta_flac`、`fuzz_media_meta_ogg`、`fuzz_media_meta_mp4`。

---

### 四、关闭 `LNV_ENABLE_MEDIA=OFF` 时零链接的验证方法

按 `03-media.md` §11 与 `14-dependencies.md` §2，未启用 Media 的构建必须做到**零解码库目标文件编入、零媒体框架动态依赖导入**。由于 `LNV_ENABLE_MEDIA` 对整个库生效（同一构建目录中不能让单个目标单独"以 `MEDIA=OFF` 构建"），且第三方静态解码库符号均为隐藏（`nm -g` / PE 导出表无法检出）、Windows MF 采用 `LoadLibraryW` 加载（静态导入表不含 `mfplat.dll`），在 `T3-DEP-01` / `T3-MED-01` 采用以下三层自动化门禁：

1. **CMake 构建图隔离与独立构建目录**：
   - `Lunivect::Media` 仅在 `LNV_ENABLE_MEDIA=ON` 时定义并加入 `Lunivect::Lunivect` 合并库；`third_party/CMakeLists.txt` 中 `lnv_dr_libs`、`lnv_ogg`、`lnv_opus`、`lnv_vorbis` 均受 `LNV_ENABLE_MEDIA` 门控；
   - 现有主测试预设以 `LNV_ENABLE_MEDIA=ON` 运行以覆盖全部 Media 单测与 fuzz；零链接检查在**专门以 `-DLNV_ENABLE_MEDIA=OFF` 配置的独立构建目录**中执行，**CI 为每个桌面系统配置一个专用 `MEDIA=OFF` 检查任务**（`Windows`、`Linux`、`macOS` 各 1 个，构建 `hello-quad`、`lunivect-gallery` 与 `Lunivect` 共享库并生成链接器 map 文件）。
2. **新增自动化检查脚本 `tools/checks/check_media_zero_link.py`（链接器 map 文件为主 + 动态依赖表为辅）**：
   - **链接器 map 文件生成**：
     - Windows（MSVC / `clang-cl` + `lld-link`）：传递 `/MAP:<target>.map`；
     - Linux（GNU ld / LLD）：传递 `-Wl,-Map=<target>.map`；
     - macOS（`ld64`）：传递 `-Wl,-map,<target>.map`。
   - **`LNV_ENABLE_MEDIA=OFF` 断言**：解析 `hello-quad`、`lunivect-gallery` 与 `Lunivect` 共享库的 map 文件，断言**不存在任何来自 `lnv_dr_libs`、`lnv_ogg`、`lnv_opus`、`lnv_vorbis` 或 `src/media/` 的输入目标文件**。
   - **动态依赖表断言（保留，专查动态链接依赖）**：
     - Windows（PE 导入表）：断言无 `mfplat.dll`、`mfreadwrite.dll`、`mf.dll`、`avcodec*`、`avformat*`、`avutil*`、`swresample*`；
     - Linux（`readelf -d` `DT_NEEDED`）：断言无 `libavcodec`/`libavformat`/`libavutil`/`libswresample`/`libopus`/`libvorbis`/`libogg`；
     - macOS（`otool -L`）：断言无 `AVFoundation`、`CoreMedia`、`VideoToolbox`（当同时 `LNV_ENABLE_AUDIO=OFF` 时亦断言无 `AudioToolbox`）。
3. **反证校验（防检查脚本空转）**：在 `LNV_ENABLE_MEDIA=ON` 构建目录中对 `test_media_audio`（及 `Lunivect` 共享库）运行同一脚本的 `--expect-present` 模式，断言 map 文件中**确实包含**来自 `lnv_dr_libs`、`lnv_ogg`、`lnv_opus`、`lnv_vorbis` 与 `src/media/` 的输入目标文件，确保静态零链接检查真有效而非恒绿。

---

## 备选方案

1. **元数据解析使用 TagLib（C++ / LGPL-2.1 or MPL-1.1）**：
   - 不选原因：引入 ~1–2 MB C++ 运行时体积与大量解析器 CVE 攻击面，MPL-1.1 与静态链接/二次分发说明更复杂，且 Phase 3 仅需只读标签子集。
2. **Linux 桌面内置自维护 `macosforge/alac` 或 FAAD2（AAC）**：
   - 不选原因：`macosforge/alac` 已停更 > 6 年（安全维护缺口）；FAAD2 为 GPL-2.0+（违反 `AGENTS.md` §2）且 AAC 涉及专利池（违反 R-14）。因此坚持 AAC/ALAC 仅由平台框架或未来可选动态 FFmpeg 提供。

---

## 后果与风险

- **体积（Windows x64 Release，仅 `LNV_ENABLE_MEDIA=ON` 承担）**：
  - Layer 1 `dr_libs` 约 **+196 KiB**；Layer 2 `xiph/ogg + opus + vorbis` 预计约 +350–500 KiB（待 `T3-DEP-01` 入库后实测回填 `14-dependencies.md`），可按需关闭 `LNV_MEDIA_CODEC_OPUS`/`VORBIS` 裁剪；自研元数据解析器约 +20–40 KiB；
  - 关闭 `LNV_ENABLE_MEDIA=OFF` 的构建由三桌面 CI 的链接器 map 文件检查证明**零解码器目标文件编入、零体积增量**。
- **元数据边界**：不支持极冷门编码（如 ID3v2 zlib 压缩帧、APE v1/v2、WMA ASF）时跳过并记录诊断，不影响音频本体播放；ID3v2 编码 0 与 ID3v1 保留原始字节由应用层选定代码页解码，兼顾中日文曲库与库体积。
- **法律边界**：平台框架 AAC 与未来 Phase 4–5 的动态 FFmpeg 遵循 `ADR-0008` 与 R-14；本 ADR 不构成法律意见。

## 验证计划（在 `T3-DEP-01` / `T3-MED-01` 执行）

1. `deps.py verify` 验证 `dr_libs` 与 `xiph`（`libogg`/`libopus`/`libvorbis` 含 `1b75110b5a`）提交哈希、SHA-256 与 `THIRD_PARTY_NOTICES.txt`；
2. 9 个 libFuzzer 目标（5 解码 + 4 元数据）全部接入 CI 60 s 冒烟；
3. 超限与边界单元测试：为 §三表中每一行构造恰好超限 1 字节/1 单位的畸形样本，验证音频流参数返回对应唯一错误码（`INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED`）、`read_frames > 65536` 正常短读、元数据单项超限跳过并置 `truncated = true` 且返回 `LNV_OK`、超大 ID3v2（> 16 MiB）跳过后音频正常播放、RF64 > 4 GiB 模拟流可正常打开；
4. `check_media_zero_link.py` 在 Windows / Linux / macOS 各自独立的 `LNV_ENABLE_MEDIA=OFF` CI 任务上通过链接器 map + 动态依赖零链接检查，并在 `LNV_ENABLE_MEDIA=ON` 构建上通过 `--expect-present` 反证。
