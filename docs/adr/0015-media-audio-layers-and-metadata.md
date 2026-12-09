# ADR-0015: Media 音频解码分层、自研元数据解析器、输入上限与零链接验证

- 状态：**Proposed**（2026-12-09，待 Claude 审定；**获批前不入库任何第三方源码**）
- 日期：2026-12-09
- 提出：Neon（T3-ADR-03，Phase 3 准备）
- 关联：`ADR-0008`（Media 后端原则）、`ADR-0013`（Accepted，基础解码归属 Media）、`ADR-0014`（Accepted，扩展编解码归属 Media）、`docs/multimedia/03-media.md`、`docs/architecture/07-memory-and-lifetime.md` §6、`docs/architecture/14-dependencies.md`、`docs/tasks/phase3-taskbook.md`（T3-DEP-01、T3-MED-01）

---

## 背景

`ADR-0013` 与 `ADR-0014` 已将全部音频解码与标签/封面提取划归可选的 **Media** 模块（`LNV_ENABLE_MEDIA`，默认可关），使 `Audio` 模块保持纯粹的设备输出、时钟与 DSP（不链接任何解码库）。

在起草 `RFC-0013`（Media 音频解码与元数据 API）及执行 `T3-DEP-01` / `T3-MED-01` 前，需在本 ADR 中定清四件事：

1. **四层音频解码后端边界**：`dr_libs`（WAV/FLAC/MP3）、`xiph`（Ogg/Opus/Vorbis）、平台原生解码器（AAC/ALAC）、可选动态 FFmpeg（LGPL-2.1+）各自的职责、路由顺序与裁剪开关；
2. **元数据解析器的自研范围**：哪些标签与容器原子由纯 C17 自研只读解析器覆盖、哪些明确不做；
3. **不可信输入的强制尺寸上限与 fuzz 覆盖**：防止超大标签、嵌套原子炸弹、Base64 封面膨胀与畸形音频帧导致 OOM 或越界；
4. **关闭 `LNV_ENABLE_MEDIA=OFF` 时零链接的自动化验证方法**：在三桌面平台 CI 中用可重复脚本证明未启用 Media 的应用不引入任何媒体框架或解码库符号。

---

## 决策建议（待 Claude 审定）

### 一、Media 音频解码四层边界

所有解码器统一挂在 `src/media/` 内部 `LnvMediaAudioDecoderVtbl` SPI 后，输入一律通过 `LnvMediaReader`（封装 `LnvFileSystem`、内存只读视图或调用方自定义读回调），**不直接调用 `fopen` 或平台路径 API**。

| 层级 | 后端 / 依赖 | 覆盖格式与输出能力 | CMake 开关（裁剪） | 符号与许可隔离 |
|---|---|---|---|---|
| **Layer 1（内置基础）** | 独立 **`dr_libs`**（`dr_wav.h`、`dr_flac.h`、`dr_mp3.h`，`ADR-0013`） | WAV（PCM S16/S24/S32、IEEE float、RF64）、FLAC（整数 S16/S24/S32 直通支持 `BITPERFECT`）、MP3（MPEG-1/2 Layer III） | 随 `LNV_ENABLE_MEDIA=ON` 默认开启（实测约 +196 KiB） | 封装在 `src/media/` 内部 TU（`DRWAV_API static` 等），**零 `dr*` 符号导出**；Unlicense / MIT-0 |
| **Layer 2（可选免版税扩展）** | **`xiph`**（`libogg` v1.3.6 + `libopus` v1.6.1 + `libvorbis` 含 `2026-08-04` UAF 修复 `1b75110b5a`，`ADR-0014`） | Ogg Opus（`.opus`/`.ogg`，48 kHz 固定标准输出含 pre-skip 裁剪）、Ogg Vorbis（`.ogg`/`.oga`） | **`LNV_MEDIA_CODEC_OPUS`**（默认 ON）、**`LNV_MEDIA_CODEC_VORBIS`**（默认 ON）；均仅在 `LNV_ENABLE_MEDIA=ON` 时生效 | 静态编入 `src/media/` 私有对象，符号隐藏（`CXX/C_VISIBILITY_PRESET hidden`），不向 `Lunivect` 公共 ABI 导出任何 `ogg_`/`opus_`/`vorbis_` 符号；BSD-3-Clause |
| **Layer 3（平台原生框架）** | Windows **Media Foundation**（`IMFSourceReader`）；macOS/iOS **AudioToolbox**（`ExtAudioFileOpenWithCallbacks`）；Android NDK **`AMediaExtractor` + `AMediaCodec`**（API 26+） | **AAC**（M4A/MP4/ADTS）、**ALAC**（M4A/MP4，AudioToolbox 与 MF 原生支持无损整数输出），以及系统额外支持的音频封装 | **`LNV_MEDIA_PLATFORM`**（默认随 `LNV_ENABLE_MEDIA=ON` 在 Win/macOS/Android 开启；Linux 上为无操作） | Windows 采用运行时延迟加载（`LoadLibraryW` 加载 `mfplat.dll` / `mfreadwrite.dll`），避免冷启动拖累与缺失 N 版 Windows 组件时启动崩溃；不分发任何专利编解码源码，也不入库停更 > 6 年的 `macosforge/alac` |
| **Layer 4（可选动态 FFmpeg）** | 运行时动态加载用户提供的 **FFmpeg LGPL-2.1+** 共享库（`libavformat`、`libavcodec`、`libavutil`、`libswresample`） | 其余容器与编解码器（含 Linux 桌面上的 AAC/ALAC/APE/WavPack 等） | **`LNV_MEDIA_FFMPEG`**（默认 **OFF**；Phase 3 仅在 SPI 中预留后端槽位与加载钩子，完整视频/容器接入按 `ADR-0008` 留待 Phase 4–5） | **严禁静态链接**；通过 `dlopen`/`LoadLibrary` 按版本 ABI 校验加载，遵循 `ADR-0008` 与 `14-dependencies.md` §2 LGPL 规则 |

#### 解码器路由与确定性规则

1. **魔数嗅探优先，不信任扩展名**：打开音频源时先读取前 ≤ 64 KiB 探测容器魔数（`RIFF`/`RF64`、`fLaC`、`OggS` + `OpusHead`/`\x01vorbis`、`ID3`/MP3 帧同步、`ftyp` MP4/M4A），忽略不可信文件扩展名。
2. **确定性路由顺序**：`Layer 1 (dr_libs)` → `Layer 2 (xiph)` → `Layer 3 (平台框架)` → `Layer 4 (可选动态 FFmpeg)`。
   - **理由**：Layer 1/2 在 Windows、macOS、Linux、Android 四平台行为逐样本一致、便于精确控制 `BITPERFECT` 整数输出、且可全量接入 CI libFuzzer；只有 Layer 1/2 未覆盖的格式（如 AAC/ALAC）才落到 Layer 3/4。
3. **清晰的能力与透明性报告**：提供 `lnv_media_audio_caps()` 查询每个格式当前由哪一层提供、以及是否支持原生整数 PCM 直通（供 Audio `BITPERFECT` 信号链显示与测试核验）。
4. **Linux 桌面无 FFmpeg 时的 AAC/ALAC**：返回 `LNV_ERR_UNSUPPORTED` 并写明原因，不伪实现、不静默失败，同步登记至 `docs/status/feature-matrix.md`。

---

### 二、自研 C17 元数据解析器范围

#### 为什么不引入 TagLib 等第三方标签库
- **TagLib** 为 LGPL-2.1 / MPL-1.1 双许可、C++ 大库（静态约 1–2 MB）且历史上有较多畸形标签越界/拒绝服务问题；
- Phase 3 播放器（`apps/player-demo` 与 Opus）仅需**只读**提取曲库展示与播放控制所需字段（标题、艺人、专辑、专辑艺人、音轨号/总轨、碟号/总碟、年份、流派、注释、时长、采样率/位深/声道/码率、ReplayGain 轨道与专辑增益/峰值、内嵌封面原始字节与 MIME），纯 C17 边界安全切片解析器仅约 1,200–1,800 行，零额外依赖、全部经 `LnvArena` 分配、100% 接入 libFuzzer。

#### 覆盖范围与明确非目标

| 格式 | 解析范围（只读，全部规范化输出合法 UTF-8） | 明确不做（Phase 3 非目标） |
|---|---|---|
| **ID3v2（2.2 / 2.3 / 2.4）**（MP3 文件头、WAV `ID3 ` 块） | Header + synchsafe 尺寸（含 v2.3/v2.4 帧头差异处理与 unsynchronisation 标志解包）；文本帧 `TIT2`/`TPE1`/`TALB`/`TPE2`/`TRCK`/`TPOS`/`TDRC`/`TYER`/`TCON`/`COMM`/`TXXX`（`REPLAYGAIN_*`）；字符编码转换（ISO-8859-1、UTF-16 BOM/BE、UTF-8 → 合法 UTF-8，非法字节替换 `U+FFFD`）；`APIC` 封面原始字节 + MIME + 图片类型 | 不做标签写回；不解压 zlib 压缩帧（`DATA_LENGTH_INDICATOR` + 压缩标志直接安全跳过，避免引入 zlib 依赖）；不处理加密帧与 ID3v1 以外的私有二进制帧；ID3v1（文件尾 128 B）仅在无 ID3v2 时作为只读回退 |
| **FLAC 元数据块** | `STREAMINFO`（采样率、声道、位深、总采样数、MD5）；`VORBIS_COMMENT`（不区分大小写键：`TITLE`/`ARTIST`/`ALBUM`/`ALBUMARTIST`/`TRACKNUMBER`/`TRACKTOTAL`/`DISCNUMBER`/`DISCTOTAL`/`DATE`/`GENRE`/`COMMENT`/`REPLAYGAIN_*`）；`METADATA_BLOCK_PICTURE`（封面类型、MIME、原始字节） | 不做标签写回；跳过 `SEEKTABLE`/`CUESHEET`/`APPLICATION`（`SEEKTABLE` 交由 `dr_flac` 内部处理） |
| **Ogg 标签**（Ogg Vorbis / Ogg Opus） | 读取前若干 Ogg 页拼装注释包（受总字节上限约束）：Vorbis 注释头（`\x03vorbis`）与 `OpusHead`（声道、pre-skip、output gain）/ `OpusTags`（含 `R128_TRACK_GAIN`/`R128_ALBUM_GAIN` 与 `METADATA_BLOCK_PICTURE` Base64 解码） | 不扫描整文件末尾统计精确时长（仅在源支持随机访问时读最后 64 KiB 找末页 `granulepos` 计算时长；流式不可 Seek 源报告未知时长 `0`） |
| **MP4 / M4A atoms** | 严格树遍历 `ftyp` → `moov`（含 32-bit 与 64-bit `largesize` box，拒绝 `size < header` 或越界回环）：`mvhd` / 首个音频 `trak` (`mdhd` / `stsd`) 提取时长与音频参数；`udta` → `meta`（含 4 字节 version/flags）→ `ilst` 提取 `©nam`/`©ART`/`©alb`/`aART`/`trkn`/`disk`/`©day`/`©gen`/`©cmt`/`----`（freeform ReplayGain）与 `covr` 封面（PNG/JPEG 类型标志） | 不做加密 DRM（`sinf`/`encv`/`enca`）；不做 MP4 写回；不解析视频轨道细节（留待 Phase 4–5 视频） |

#### 封面图解码边界（保持模块依赖洁净）
- 元数据解析器**只提取并校验**封面的原始字节（验证 PNG/JPEG 魔数）与 MIME 类型，**不让 `Media` 强依赖 `Image` 模块**；应用或 UI 拿到封面字节后，可按需送入 `Image` 模块（Wuffs，已内置像素上限保护）解码为 GPU 纹理。

---

### 三、不可信输入的强制尺寸上限（安全门禁）

遵循 `07-memory-and-lifetime.md` §6 与 `AGENTS.md` §4，所有解码与元数据解析器在进入任何分配或第三方解码调用前，必须校验以下硬上限（调用方可通过配置结构体**调低**，但**不可超过硬上限**；超限时一律返回 `LNV_ERR_LIMIT_EXCEEDED`）：

| 类别 | 项目 | 默认 / 硬上限 | 超限处理 |
|---|---|---|---|
| **输入流** | 单音频文件 / 源逻辑大小 | **4 GiB**（`4ULL << 30`） | 拒绝打开，返回 `LNV_ERR_LIMIT_EXCEEDED` |
| **音频参数** | 声道数 | **1–8**（最高 7.1） | 返回 `LNV_ERR_LIMIT_EXCEEDED` / `UNSUPPORTED` |
| **音频参数** | 采样率 | **8,000–384,000 Hz** | 返回 `LNV_ERR_LIMIT_EXCEEDED` |
| **音频参数** | 声明的总采样帧数 | **≤ 33,177,600,000 帧**（24 小时 @ 384 kHz；全部字节计算用溢出检查辅助函数） | 返回 `LNV_ERR_LIMIT_EXCEEDED` |
| **音频解码** | 单次 `read_frames` 请求帧数 | **≤ 65,536 帧** | 返回 `LNV_ERR_INVALID_ARGUMENT` / `LIMIT_EXCEEDED` |
| **元数据扫描** | 单个源元数据解析总读取字节 | **≤ 16 MiB**（含标签块与封面；超出后停止扫描或拒收） | 返回 `LNV_ERR_LIMIT_EXCEEDED` |
| **元数据文本** | 单条标签值长度（UTF-8） | **≤ 64 KiB** | 返回 `LNV_ERR_LIMIT_EXCEEDED`（或在宽容模式下拒绝超长字段并记诊断，不截断半个 UTF-8 码点） |
| **元数据条目** | 单文件总标签项 / 帧数 | **≤ 1,024 条** | 停止继续追加并记截断标志 |
| **内嵌封面** | 单张封面原始字节 / Base64 编码输入 | **≤ 16 MiB** 原始字节 / **≤ 22 MiB** Base64 文本 | 跳过或返回 `LNV_ERR_LIMIT_EXCEEDED`（Base64 解码前先校长度，防膨胀炸弹） |
| **内嵌封面** | 单文件提取封面张数 | **≤ 8 张** | 忽略超出部分 |
| **容器结构** | MP4 box / ID3 / FLAC 嵌套深度与同级 box 扫描数 | 深度 **≤ 16 层**，单文件扫描 box/块数 **≤ 4,096 个** | 返回 `LNV_ERR_LIMIT_EXCEEDED`（防循环/巨量空 box 拒绝服务） |
| **Ogg 同步** | 单包（packet）最大字节与起始页扫描数 | 单包 **≤ 1 MiB**，头部标签最多扫描 **≤ 64 页** | 返回 `LNV_ERR_LIMIT_EXCEEDED` |

#### Fuzz 目标清单（全部接入 CI 60 s 冒烟）
- 解码器（5 个）：`fuzz_media_wav`、`fuzz_media_flac`、`fuzz_media_mp3`、`fuzz_media_ogg_opus`、`fuzz_media_ogg_vorbis`；
- 自研元数据解析器（4 个）：`fuzz_media_meta_id3`、`fuzz_media_meta_flac`、`fuzz_media_meta_ogg`、`fuzz_media_meta_mp4`。

---

### 四、关闭 `LNV_ENABLE_MEDIA=OFF` 时零链接的验证方法

按 `03-media.md` §11 与 `14-dependencies.md` §2，未启用 Media 的应用必须做到**零媒体框架导入、零解码库代码编入**。在 `T3-DEP-01` / `T3-MED-01` 接入以下三层自动化门禁：

1. **CMake 构建图隔离**：
   - `Lunivect::Media` 仅在 `LNV_ENABLE_MEDIA=ON` 时定义并加入 `Lunivect::Lunivect` 合并库；`third_party/CMakeLists.txt` 中 `lnv_dr_libs`、`lnv_ogg`、`lnv_opus`、`lnv_vorbis` 均受 `LNV_ENABLE_MEDIA` 门控；
   - `hello-quad` 与 `gallery`（纯 GUI / Render2D 验证程序）默认以 `LNV_ENABLE_MEDIA=OFF` 构建。
2. **新增自动化检查脚本 `tools/checks/check_media_zero_link.py`（接入 CTest 与 CI）**：
   - 在 `LNV_ENABLE_MEDIA=OFF` 的 CI 构建中，对 `hello-quad`、`gallery` 与 `Lunivect` 动态库执行平台二进制检查，发现任一违规即失败：
     - **Windows（PE）**：读取 PE 导入表（Python 解析或 `dumpbin /IMPORTS`）与导出表，断言不存在 `mfplat.dll`、`mfreadwrite.dll`、`mf.dll`、`avcodec*`、`avformat*`、`avutil*`、`swresample*`，且导出/符号表不含 `lnv_media_*`、`drwav_`、`drflac_`、`drmp3_`、`opus_`、`vorbis_`、`ogg_`；
     - **Linux（ELF）**：读取 `readelf -d`（`DT_NEEDED`）与 `nm -g`/`nm -u`，断言不存在 `libavcodec`/`libavformat`/`libavutil`/`libswresample`/`libopus`/`libvorbis`/`libogg` 依赖，且无 `lnv_media_*`、`drwav_`、`drflac_`、`drmp3_` 符号；
     - **macOS（Mach-O）**：读取 `otool -L` 与 `nm -g`/`nm -u`，断言不存在 `AVFoundation`、`CoreMedia`、`VideoToolbox` 链接与 `lnv_media_*`、`ExtAudioFile*`、`AudioFileOpen*`、`drwav_`/`drflac_`/`drmp3_`/`opus_`/`vorbis_` 符号（当同时关闭 `LNV_ENABLE_AUDIO=OFF` 时，亦断言无 `AudioToolbox` 链接）。
3. **反证校验（防检查脚本空转）**：同时在 `LNV_ENABLE_MEDIA=ON` 构建的 `test_media_audio` 目标上断言确实存在 `lnv_media_*` 符号，确保检查脚本有效而非恒绿。

---

## 备选方案

1. **元数据解析使用 TagLib（C++ / LGPL-2.1 or MPL-1.1）**：
   - 不选原因：引入 ~1–2 MB C++ 运行时体积与大量解析器 CVE 攻击面，MPL-1.1 与静态链接/二次分发说明更复杂，且 Phase 3 仅需只读标签子集。
2. **Linux 桌面内置自维护 `macosforge/alac` 或 FAAD2（AAC）**：
   - 不选原因：`macosforge/alac` 已停更 > 6 年（安全维护缺口）；FAAD2 为 GPL-2.0+（违反 `AGENTS.md` §2）且 AAC 涉及专利池（违反 R-14）。因此坚持 AAC/ALAC 仅由平台框架或可选动态 FFmpeg 提供。

---

## 后果与风险

- **体积（Windows x64 Release，仅 `LNV_ENABLE_MEDIA=ON` 承担）**：
  - Layer 1 `dr_libs` 约 **+196 KiB**；Layer 2 `xiph/ogg + opus + vorbis` 预计约 +350–500 KiB（待 `T3-DEP-01` 入库后实测回填 `14-dependencies.md`），可按需关闭 `LNV_MEDIA_CODEC_OPUS`/`VORBIS` 裁剪；自研元数据解析器约 +20–40 KiB；
  - 关闭 `LNV_ENABLE_MEDIA=OFF` 的基础 GUI 与仅 Audio 应用均由 CI 脚本证明**零链接、零体积增量**。
- **元数据边界**：不支持极冷门编码（如 ID3v2 zlib 压缩帧、APE v1/v2、WMA ASF）时跳过并记录诊断，不影响音频本体播放；后续可按真实曲库反馈平滑扩展。
- **法律边界**：`LNV_MEDIA_FFMPEG` 与平台框架 AAC 遵循 `ADR-0008` 与 R-14；本 ADR 不构成法律意见。

## 验证计划（ADR 获批后在 `T3-DEP-01` / `T3-MED-01` 执行）

1. `deps.py verify` 验证 `dr_libs` 与 `xiph`（`libogg`/`libopus`/`libvorbis` 含 `1b75110b5a`）提交哈希、SHA-256 与 `THIRD_PARTY_NOTICES.txt`；
2. 9 个 libFuzzer 目标（5 解码 + 4 元数据）全部接入 CI 60 s 冒烟；
3. 超限单元测试：为每类硬上限构造恰好超限 1 字节的畸形样本，验证返回 `LNV_ERR_LIMIT_EXCEEDED` 且无 OOM/越界；
4. `check_media_zero_link.py` 在 Windows / Linux / macOS CI 上验证 `LNV_ENABLE_MEDIA=OFF` 零链接与 `LNV_ENABLE_MEDIA=ON` 反证通过。
