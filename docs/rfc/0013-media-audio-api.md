# RFC-0013: Media 模块音频解码、元数据解析与流桥接公共 API

- 状态：**Accepted**（2026-12-09，Claude）
- 作者：Neon
- 审查者：Claude（2026-12-09 审定）
- 关联任务 / ADR / RFC：`T3-RFC-02`、`T3-DEP-01`、`T3-MED-01`、`T3-VAL-01`；`ADR-0008`、`ADR-0013`（Accepted）、`ADR-0014`（Accepted）、`ADR-0015`（Accepted，Media 音频四层边界、自研元数据、输入上限与零链接验证）；`RFC-0012`（Accepted，Audio 公共 API）；`docs/multimedia/03-media.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`

---

## 动机

`ADR-0015` 已确定 Media 音频部分的全部架构决策：
- **四层解码边界**：Layer 1 独立 `dr_libs`（WAV 含 RF64 / FLAC / MP3）→ Layer 2 可选 `xiph`（Ogg Opus / Vorbis）→ Layer 3 平台媒体框架（Win MF 延迟加载、macOS `AudioFileOpenWithCallbacks` + `ExtAudioFileWrapAudioFileID`、Android API 28+ 自定义数据源与 API 26–27 仅 fd 路径，能力一律运行时探测）→ Layer 4 动态 FFmpeg 留待 Phase 4–5（Phase 3 不提供 `LNV_MEDIA_FFMPEG` 开关）；
- **纯 C17 自研只读元数据解析器**：覆盖 ID3v2/v1（保留编码 0 / ID3v1 原始字节与旧式 8 位标志）、FLAC、Ogg（串接流时长报告 `0`、Opus 减 `pre-skip`）、MP4 atoms，且**不引入 TagLib、不强依赖 `Image` 模块**；
- **严格不可信输入上限与两类确定性结果**：音频流参数损坏/不支持/超限按唯一错误码失败；元数据单项超限仅跳过并置 `truncated = true` 返回 `LNV_OK`；流式源不设 4 GiB 上限以保留 RF64 > 4 GiB 支持；`read_frames > 65,536` 拉取式短读；
- **关闭 `LNV_ENABLE_MEDIA=OFF` 时零链接**：三桌面平台独立 `OFF` CI 任务通过链接器 map 文件与动态依赖表双重核验。

本 RFC 冻结 `include/lunivect/media.h` 的 Phase 3 音频子集公共 C17/C++17 API（标 `@stability experimental`），并保持对 Phase 4–5 视频解码与 `LnvMediaPlayer` 的前向兼容。`LnvMediaSource`、`LnvMediaMetadata` 与 `LnvMediaAudioDecoder` 仅复用 `include/lunivect/audio.h` 的数据类型（`LnvAudioSpec`/`LnvAudioFormat`），不产生对 `Lunivect::Audio` 的链接依赖；仅 `LnvMediaAudioFeeder` 位于独立翻译单元（`src/media/audio_feeder.c`），在 `LNV_ENABLE_AUDIO=ON` 时编译并链接 `Lunivect::Audio`（详见 §四 兼容性）。

---

## 范围

| 部分 | 本 RFC（Phase 3） | 延后 / 归属他处 |
|---|---|---|
| `LnvMediaReader` 抽象（文件/`LnvFileSystem`、内存、自定义读回调 + 可选 OS fd + 可选 `cancel`） | 完整定义 | — |
| 运行时能力探测 `lnv_media_audio_caps`（Layer 1–3 实测结果） | 完整定义 | — |
| `LnvMediaSource`（魔数嗅探、轨道枚举、前向兼容轨道种类枚举） | 完整定义 | 视频/字幕解码留 Phase 4–5 |
| `LnvMediaMetadata`（自研只读标签、多值回落 `extra_tags`、21 种封面类型透传、CJK 旧式 8 位原始字节、ReplayGain、`truncated` 位掩码） | 完整定义 | 标签写回非目标 |
| `LnvMediaAudioDecoder`（拉取式解码、编码器延迟/尾部填充裁剪、精确/快速 Seek、`BITPERFECT` 整数输出、65,536 帧短读、Windows COM/MF 线程规则） | 完整定义 | — |
| `LnvMediaAudioFeeder`（独立 TU 仅 `LNV_ENABLE_AUDIO=ON` 编译；独立线程定时等待、异步零 IO Seek、无缝切换与 `take_finished` 边界回报、离线手动泵模式） | 完整定义 | — |
| 视频轨道硬解、GPU 零拷贝 `LnvVideoFrame`、字幕、`LnvMediaPlayer`、Layer 4 动态 FFmpeg | 仅预留枚举与句柄标签段 `0x68–0x6F` | Phase 4–5（后续 RFC） |

---

## 详细设计

### 一、对象、句柄标签预留与线程模型

#### 1.1 系统对象与句柄标签预留

```c
#include <lunivect/core.h>
#include <lunivect/audio.h> /* reuses LnvAudioSpec, LnvAudioFormat; feeder uses LnvAudioOutput/LnvAudioStream */

typedef struct LnvMediaSource       LnvMediaSource;       /* system object: opened container/stream + reader */
typedef struct LnvMediaMetadata     LnvMediaMetadata;     /* immutable metadata arena snapshot; owned by caller */
typedef struct LnvMediaAudioDecoder LnvMediaAudioDecoder; /* system object: stateful pull-based PCM decoder */
typedef struct LnvMediaAudioFeeder  LnvMediaAudioFeeder;  /* system object: decoder -> LnvAudioStream bridge (LNV_HAS_AUDIO) */

/* Handle tag partition inside 0x68..0x6F (07-memory-and-lifetime.md §1, split in RFC-0012):
 *   Phase 3 audio-only Media uses opaque pointers for long-lived system objects above.
 *   Tags 0x68..0x6F are reserved for Phase 4+ Media entity handles (e.g. video frame / subtitle):
 *     0x69 = LNV_HANDLE_TAG_MEDIA_VIDEO_FRAME (reserved, Phase 4)
 *     0x6A = LNV_HANDLE_TAG_MEDIA_SUBTITLE    (reserved, Phase 4)
 */
```

- **零全局可变状态（`ADR-0007`）**：所有创建与查询函数均显式接收 `LnvContext *ctx`（或父对象指针），全部堆分配经 `ctx` 的线程安全 `LnvAllocator`，错误信息写入调用线程的每线程错误槽（Windows Layer 3 `MFStartup`/`MFShutdown` 引用计数属于进程级 OS 运行时初始化，按 §3.5 规则处理）。
- **对象归属与并发规则**：
  - `LnvMediaSource` 持有底层 `LnvMediaReader` 读游标：**同一 `LnvMediaSource` 同时最多挂载 1 个活跃 `LnvMediaAudioDecoder`**（若已有活跃解码器，再次 `decoder_create` 返回 `LNV_ERR_BUSY`）；`decoder` 借用 `source`，必须在销毁 `source` 前先销毁 `decoder`（Debug 断言检出提前销毁 `source`）；
  - `LnvMediaSource` 与 `LnvMediaAudioDecoder` 支持在任意后台解码线程创建、读取与销毁（**单实例不可并发调用**，见 §1.2）；
  - **`LnvMediaReader` 回调线程归属**：`read`/`seek`/`tell`/`total_size`/`get_fd`/`close` 始终在**当前使用该 `LnvMediaSource` 的线程**上被调用；一旦挂载该源的 `LnvMediaAudioDecoder` 被交给非手动模式的 `LnvMediaAudioFeeder`，这些回调便在该 feeder 的后台供流线程上执行。仅可选的 `cancel` 回调在 `lnv_media_audio_feeder_destroy` 期间由 `[owner-thread]` 调用以打断阻塞中的 `read`；
  - **`lnv_media_source_open_fs` 对 `LnvFileSystem` 的线程与 seek 约定**：经核对 `include/lunivect/core/fs.h` 与 `src/core/fs.c`，内置的 `lnv_native_file_system()` 与 `LnvDirFileSystem` 在初始化后均为无状态/只读，支持跨线程调用 `open_read`/`read`/`size`/`close`（单个 `LnvFile *` 句柄仍遵循单线程使用）；应用传入自定义 `LnvFileSystem` 时，须保证其 `open_read`/`read`/`size`/`close` 允许在使用该 `source` 的线程（含 feeder 后台线程）上调用。另因 `LnvFileSystem` 接口不含 `seek` 回调：当 `fs == lnv_native_file_system()` 时，Media 直接使用原生 OS 文件句柄以支持 64 位随机 seek（含 > 4 GiB RF64）及 Android API 26–27 `fd` 路径，且按 `fs.h` 警示**绝不对用户媒体文件调用 `fs->map`**（避免外部截断触发 SIGBUS）；当传入其他自定义 `LnvFileSystem` 时视作前向流（`is_seekable == false`），需要随机定位的自定义源应改用 `lnv_media_source_open_reader`；
  - **解码器挂载 feeder 期间的独占期（Debug 检测）**：当 `LnvMediaAudioDecoder` 作为当前解码器或 `queue_next` 排队解码器挂载在 `LnvMediaAudioFeeder` 上期间（直至 `lnv_media_audio_feeder_take_finished` 取回旧解码器或 `lnv_media_audio_feeder_destroy` 返回），应用**不得**对其（及其底层 `LnvMediaSource`）调用任何 `lnv_media_audio_decoder_*` 或 `lnv_media_source_*` 函数；解码器与源内部维护原子 `attached_to_feeder` 标志，**Debug 下直接断言失败、Release 下返回 `LNV_ERR_BUSY`**；
  - `LnvMediaMetadata` 构造完成后**不可变**，与 `source` 解耦（销毁 `source` 后 `metadata` 仍有效），可跨线程只读共享，直至调用方执行 `lnv_media_metadata_destroy`；
  - `LnvMediaAudioFeeder` 的控制接口在 `LnvAudioOutput` 所属 `[owner-thread]` 调用，内部独立轻线程严格作为该 `LnvAudioStream` 的唯一 `[feeder-thread]`；`lnv_media_audio_feeder_destroy` 会先通知停止（并调用可选 `reader->cancel`）并 join 内部线程再返回，保证调用方随后调用 `lnv_audio_stream_destroy` 满足 `RFC-0012` §1.1 的 `feeder_in_flight == 0` 前提。

#### 1.2 线程归属表

| 线程类别 | 允许调用的接口 | 约束 |
|---|---|---|
| **`[any-thread]`（单实例非并发）** | `lnv_media_audio_caps`、`lnv_media_source_open_*`、`lnv_media_source_destroy`、`lnv_media_source_audio_track_*`、`lnv_media_source_read_metadata`、`lnv_media_audio_decoder_*` | `ctx` 的 `LnvAllocator` 线程安全；同一 `source`/`decoder` 实例不可多线程同时调用；挂载在 feeder 期间禁止应用直接访问 |
| **`[any-thread]`（只读并发安全）** | `lnv_media_metadata_view`、`lnv_media_metadata_destroy`（无其他读者时） | 元数据快照不可变 |
| **`[owner-thread]`**（与目标 `LnvAudioOutput` 同属主线程） | `lnv_media_audio_feeder_*` 全部控制函数（`create`/`destroy`/`seek`/`queue_next`/`take_finished`/`stats`/`pump`） | Debug 断言属主线程，违规返回 `LNV_ERR_WRONG_THREAD`；属主线程**绝不做任何解码器或文件 IO** |
| **`[audio-thread]`** | **严禁调用任何 `lnv_media_*` 函数；也严禁向 feeder 发条件变量/信号量信号** | Media 全部属于非实时路径；feeder 通过定时等待轮询环空位 |

---

### 二、输入上限常量与确定性错误码规则（`ADR-0015` §三）

```c
#define LNV_MEDIA_MAX_MEMORY_SOURCE_BYTES (1024ULL * 1024ULL * 1024ULL) /* 1 GiB cap on memory reader */
#define LNV_MEDIA_MAX_CHANNELS            8u                            /* up to 7.1 */
#define LNV_MEDIA_MIN_SAMPLE_RATE         8000u
#define LNV_MEDIA_MAX_SAMPLE_RATE         384000u
#define LNV_MEDIA_MAX_TOTAL_FRAMES        33177600000ULL                /* 24 h @ 384 kHz */
#define LNV_MEDIA_MAX_READ_FRAMES         65536u                        /* pull clamp per read_frames */
#define LNV_MEDIA_MAX_TAG_VALUE_BYTES     (64u * 1024u)                 /* 64 KiB per text value */
#define LNV_MEDIA_MAX_TEXT_TOTAL_BYTES    (1024u * 1024u)               /* 1 MiB retained text total */
#define LNV_MEDIA_MAX_TAG_ENTRIES         1024u
#define LNV_MEDIA_MAX_COVER_BYTES         (16u * 1024u * 1024u)         /* 16 MiB raw cover */
#define LNV_MEDIA_MAX_COVER_BASE64_BYTES  (22u * 1024u * 1024u)         /* 22 MiB Base64 input */
#define LNV_MEDIA_MAX_COVERS_TOTAL_BYTES  (32u * 1024u * 1024u)         /* 32 MiB retained covers total */
#define LNV_MEDIA_MAX_COVERS              8u
#define LNV_MEDIA_MAX_NONSEEK_META_BYTES  (16u * 1024u * 1024u)         /* 16 MiB unseekable meta scan */
#define LNV_MEDIA_MAX_ID3V2_SKIP_BYTES    (256u * 1024u * 1024u)        /* 256 MiB spec max ID3v2 skip */
#define LNV_MEDIA_MAX_CONTAINER_DEPTH     16u
#define LNV_MEDIA_MAX_BOX_SCAN            4096u
#define LNV_MEDIA_MAX_OGG_PACKET_BYTES    (1024u * 1024u)               /* 1 MiB Ogg packet */
#define LNV_MEDIA_MAX_OGG_HEADER_PAGES    64u

typedef struct LnvMediaLimits {
    uint32_t size;
    uint32_t max_tag_value_bytes;    /* 0 = default (64 KiB); clamped <= hard cap */
    uint32_t max_text_total_bytes;   /* 0 = default (1 MiB) */
    uint32_t max_tag_entries;        /* 0 = default (1024) */
    uint32_t max_cover_bytes;        /* 0 = default (16 MiB) */
    uint32_t max_covers_total_bytes; /* 0 = default (32 MiB) */
    uint32_t max_covers;             /* 0 = default (8) */
    uint32_t max_nonseek_meta_bytes; /* 0 = default (16 MiB) */
} LnvMediaLimits;
```

- **两类唯一确定结果（严禁模糊的"A 或 B"）**：
  1. **音频流参数与内存源**：
     - 内存源 `size > 1 GiB` → `LNV_ERR_LIMIT_EXCEEDED`（流式 `fs` / 自定义 `reader` **不设 4 GiB 上限**，支持 RF64 > 4 GiB）；
     - 流头 `channels == 0 || sample_rate == 0` → `LNV_ERR_INVALID_DATA`（损坏文件）；
     - `channels > 8 || sample_rate < 8000 || sample_rate > 384000` → `LNV_ERR_UNSUPPORTED`（合法但超出支持范围）；
     - 声明总帧数 `> 33,177,600,000` 或字节尺寸计算溢出 → `LNV_ERR_LIMIT_EXCEEDED`；
     - `read_frames` 请求 `> 65,536` 帧 → 拉取式短读，钳位输出至多 `65,536` 帧并返回 `LNV_OK`。
  2. **元数据解析**：任何文本、封面、条目数、不可 seek 读取字节、容器深度/box 数或 Ogg 头部包/页数触达上限时，**仅跳过超限项（或停止扫描剩余元数据）**，在结果中置 `truncated = true` 及对应 `truncated_flags` 位，整体返回 **`LNV_OK`**；对于可 seek 源，超大帧/box 直接 seek 跳过不计入读取字节；对于最高 256 MiB 的超大 ID3v2 标签，仍按标签头声明尺寸跳过至音频开头，确保音频照常播放。

---

### 三、完整 C API 声明（`include/lunivect/media.h`）

#### 3.1 编解码器、分层与运行时能力探测

```c
typedef uint32_t LnvMediaCodec;
#define LNV_MEDIA_CODEC_UNKNOWN 0u
#define LNV_MEDIA_CODEC_WAV     1u /* PCM S16/S24/S32, IEEE float, RF64 */
#define LNV_MEDIA_CODEC_FLAC    2u
#define LNV_MEDIA_CODEC_MP3     3u
#define LNV_MEDIA_CODEC_OPUS    4u
#define LNV_MEDIA_CODEC_VORBIS  5u
#define LNV_MEDIA_CODEC_AAC     6u
#define LNV_MEDIA_CODEC_ALAC    7u

typedef uint32_t LnvMediaBackendLayer;
#define LNV_MEDIA_LAYER_NONE            0u
#define LNV_MEDIA_LAYER_BUILTIN_DR_LIBS 1u /* Layer 1: dr_wav / dr_flac / dr_mp3 */
#define LNV_MEDIA_LAYER_XIPH            2u /* Layer 2: libogg + libopus / libvorbis */
#define LNV_MEDIA_LAYER_PLATFORM        3u /* Layer 3: Win MF / macOS AudioToolbox / Android MediaCodec */
#define LNV_MEDIA_LAYER_EXTERNAL_FFMPEG 4u /* Layer 4: reserved for Phase 4-5 dynamic FFmpeg */

typedef struct LnvMediaCodecCaps {
    LnvMediaCodec        codec;
    LnvMediaBackendLayer layer;
    bool                 supported;                    /* runtime-probed (NOT hardcoded!) */
    bool                 supports_integer_passthrough; /* true if native integer PCM output supports BITPERFECT */
    bool                 supports_custom_reader;       /* false on Android API 26-27 Layer 3 (fd-only) */
    bool                 supports_fd_reader;           /* true if fd-backed source works */
    char                 detail[64];                   /* e.g. "dr_flac", "mf:unavailable (no mfplat.dll)", "android-api26-fd-only" */
} LnvMediaCodecCaps;

/** Runtime-probed codec capabilities across Layers 1-3. Pass out_caps == NULL or max == 0 to query count. */
LNV_API LnvResult lnv_media_audio_caps(LnvContext *ctx, LnvMediaCodecCaps *out_caps,
                                       uint32_t max, uint32_t *out_count);
```

#### 3.2 输入源抽象 `LnvMediaReader` 与 `LnvMediaSource`

```c
typedef uint32_t LnvMediaSeekOrigin;
#define LNV_MEDIA_SEEK_SET 0u
#define LNV_MEDIA_SEEK_CUR 1u
#define LNV_MEDIA_SEEK_END 2u

typedef struct LnvMediaReaderFd {
    int     fd;     /* borrowed OS file descriptor (dup'd internally if needed), or -1 if unavailable */
    int64_t offset; /* byte offset into fd (e.g. uncompressed Android AAsset offset) */
    int64_t length; /* byte length within fd, or -1 if until EOF */
} LnvMediaReaderFd;

typedef struct LnvMediaReader {
    uint32_t size;
    /** Read up to `bytes` into `out_buf`. Returns bytes read (0 = EOF), or < 0 on IO error. */
    int64_t (*read)(void *user, void *out_buf, size_t bytes);
    /** Optional (NULL = unseekable stream). Returns new absolute byte offset >= 0, or < 0 on error. */
    int64_t (*seek)(void *user, int64_t offset, LnvMediaSeekOrigin origin);
    /** Optional (NULL = unseekable). Returns current byte offset >= 0, or < 0 on error. */
    int64_t (*tell)(void *user);
    /** Optional (NULL = unknown size). Returns total byte size >= 0, or < 0 if unknown. */
    int64_t (*total_size)(void *user);
    /** Optional (NULL = no OS fd). Used on Android API 26-27 Layer 3 (AMediaExtractor_setDataSourceFd). */
    bool    (*get_fd)(void *user, LnvMediaReaderFd *out_fd);
    /** Optional thread-safe, idempotent cancellation hook invoked from [owner-thread] during
     *  lnv_media_audio_feeder_destroy before joining the feeder thread, to unblock a slow read()
     *  (e.g. closing a network socket). NULL = caller bounds read() latency via its own timeout. */
    void    (*cancel)(void *user);
    /** Optional cleanup invoked when LnvMediaSource is destroyed. */
    void    (*close)(void *user);
    void    *user;
} LnvMediaReader;

typedef struct LnvMediaSourceDesc {
    uint32_t       size;
    LnvMediaLimits limits;          /* zero-initialized = hard-cap defaults */
    bool           copy_memory;     /* open_memory only: true = copy buffer into source; false = caller keeps alive */
} LnvMediaSourceDesc;

LNV_API LnvResult lnv_media_source_open_fs(LnvContext *ctx, LnvFileSystem *fs, const char *path,
                                           const LnvMediaSourceDesc *desc, LnvMediaSource **out_source);
LNV_API LnvResult lnv_media_source_open_memory(LnvContext *ctx, const void *data, size_t size,
                                               const LnvMediaSourceDesc *desc, LnvMediaSource **out_source);
LNV_API LnvResult lnv_media_source_open_reader(LnvContext *ctx, const LnvMediaReader *reader,
                                               const LnvMediaSourceDesc *desc, LnvMediaSource **out_source);
LNV_API void      lnv_media_source_destroy(LnvMediaSource *source);
```

#### 3.3 轨道枚举（前向兼容 Phase 4 视频/字幕）

```c
typedef uint32_t LnvMediaTrackKind;
#define LNV_MEDIA_TRACK_UNKNOWN  0u
#define LNV_MEDIA_TRACK_AUDIO    1u
#define LNV_MEDIA_TRACK_VIDEO    2u /* enumerated in containers; decoding deferred to Phase 4 */
#define LNV_MEDIA_TRACK_SUBTITLE 3u /* enumerated in containers; decoding deferred to Phase 4 */

typedef struct LnvMediaAudioTrackInfo {
    uint32_t             track_index;
    LnvMediaTrackKind    kind;                 /* LNV_MEDIA_TRACK_AUDIO */
    LnvMediaCodec        codec;
    LnvMediaBackendLayer backend_layer;
    LnvAudioSpec         native_spec;          /* format/sample_rate/channels/valid_bits (RFC-0012) */
    uint64_t             total_frames;         /* 0 if unknown / unseekable / chained Ogg (post-trim: delay/pre_skip & padding removed) */
    int64_t              duration_ns;          /* 0 if unknown / unseekable / chained Ogg */
    uint32_t             bitrate_bps;          /* 0 if unknown */
    uint32_t             opus_pre_skip;        /* OpusHead.pre_skip samples (0 for non-Opus) */
    int16_t              opus_output_gain_q8;  /* informational ONLY: OpusHead.output_gain in Q7.8 dB; already applied by decoder (RFC 7845 §5.1) */
    bool                 is_seekable;
    bool                 is_chained_ogg;       /* true if chained Ogg detected -> total_frames/duration_ns == 0 */
    bool                 is_bitperfect_capable;/* true if native integer PCM output without lossy float round-trip */
    char                 container_name[16];   /* e.g. "wav", "rf64", "flac", "mp3", "ogg", "mp4" */
} LnvMediaAudioTrackInfo;

LNV_API uint32_t  lnv_media_source_audio_track_count(const LnvMediaSource *source);
LNV_API LnvResult lnv_media_source_audio_track_info(const LnvMediaSource *source, uint32_t track_index,
                                                    LnvMediaAudioTrackInfo *out_info);
```

- **Opus `output_gain` 与 `R128_*` 电平基准（RFC 7845 §5.1 / §5.2.1）**：`LnvMediaAudioDecoder` 在解码 Opus 时**默认已应用 `OpusHead.output_gain`**；`LnvMediaAudioTrackInfo::opus_output_gain_q8` 仅作信息展示，应用**不得**重复叠加该增益。`LnvMediaReplayGain::r128_track_gain_db` 与 `r128_album_gain_db` 均定义为**相对于已应用 `output_gain` 之后的解码输出电平**的增益（应用可直接在播放增益中叠加 `R128_*`）。

#### 3.4 只读元数据接口（多值规则、21 种封面透传、CJK 旧式 8 位原始字节与 `truncated` 位掩码）

```c
typedef uint32_t LnvMediaMetaSourceFormat;
#define LNV_MEDIA_META_NONE  0u
#define LNV_MEDIA_META_ID3V2 1u
#define LNV_MEDIA_META_ID3V1 2u
#define LNV_MEDIA_META_FLAC  3u
#define LNV_MEDIA_META_OGG   4u
#define LNV_MEDIA_META_MP4   5u

typedef uint32_t LnvMediaMetaTruncatedFlags;
#define LNV_MEDIA_TRUNC_TEXT_VALUE           (1u << 0) /* a text tag exceeded max_tag_value_bytes */
#define LNV_MEDIA_TRUNC_TEXT_TOTAL           (1u << 1) /* retained text reached max_text_total_bytes */
#define LNV_MEDIA_TRUNC_ENTRY_COUNT          (1u << 2) /* tag count reached max_tag_entries */
#define LNV_MEDIA_TRUNC_COVER_SIZE           (1u << 3) /* a cover exceeded max_cover_bytes or Base64 cap */
#define LNV_MEDIA_TRUNC_COVER_TOTAL          (1u << 4) /* retained covers reached total byte or count cap */
#define LNV_MEDIA_TRUNC_NONSEEK_READ         (1u << 5) /* non-seekable metadata scan reached byte cap */
#define LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP (1u << 6) /* ID3v2 tag > scan cap; skipped via header size */
#define LNV_MEDIA_TRUNC_CONTAINER_LIMIT      (1u << 7) /* box depth > 16 or box count > 4096 */
#define LNV_MEDIA_TRUNC_OGG_LIMIT            (1u << 8) /* Ogg packet > 1 MiB or header > 64 pages */

typedef struct LnvMediaTextField {
    const char    *utf8;           /* valid NUL-terminated UTF-8 (NULL if field absent; invalid bytes -> U+FFFD) */
    uint32_t       utf8_size;      /* byte length excluding NUL */
    const uint8_t *raw_bytes;      /* non-NULL iff is_legacy_8bit == true (unmodified ID3v2 enc=0 / ID3v1 bytes) */
    uint32_t       raw_size;       /* byte length of raw_bytes */
    bool           is_legacy_8bit; /* true for ID3v2 encoding 0 or ID3v1: app may re-decode raw_bytes as GBK/Shift-JIS */
} LnvMediaTextField;

typedef struct LnvMediaTagPair {
    LnvMediaTextField key;
    LnvMediaTextField value;
} LnvMediaTagPair;

typedef uint32_t LnvMediaCoverType;
/* Named constants for the 4 most common ID3v2 APIC / FLAC PICTURE types (standard values 0..20).
 * All other standard ID3v2/FLAC picture type values (1, 2, 5..7, 9..20) are passed through VERBATIM;
 * out-of-spec values (> 20) are mapped to LNV_MEDIA_COVER_OTHER (0). */
#define LNV_MEDIA_COVER_OTHER  0u
#define LNV_MEDIA_COVER_FRONT  3u
#define LNV_MEDIA_COVER_BACK   4u
#define LNV_MEDIA_COVER_ARTIST 8u

typedef struct LnvMediaCoverArt {
    LnvMediaCoverType type;     /* ID3v2 APIC / FLAC PICTURE 0..20 verbatim (values > 20 -> 0) */
    char              mime[64]; /* e.g. "image/jpeg", "image/png" */
    const uint8_t    *data;     /* verified PNG/JPEG magic bytes; NOT decoded (Media does not depend on Image) */
    uint32_t          size;     /* <= LNV_MEDIA_MAX_COVER_BYTES */
} LnvMediaCoverArt;

typedef struct LnvMediaReplayGain {
    bool  has_track_gain;
    float track_gain_db;
    bool  has_track_peak;
    float track_peak;
    bool  has_album_gain;
    float album_gain_db;
    bool  has_album_peak;
    float album_peak;
    bool  has_r128_track_gain;
    float r128_track_gain_db;  /* relative to post-OpusHead.output_gain decoded level (RFC 7845 §5.2.1) */
    bool  has_r128_album_gain;
    float r128_album_gain_db;  /* relative to post-OpusHead.output_gain decoded level (RFC 7845 §5.2.1) */
} LnvMediaReplayGain;

typedef struct LnvMediaMetadataView {
    LnvMediaMetaSourceFormat   source_format;
    LnvMediaTextField          title;
    LnvMediaTextField          artist;
    LnvMediaTextField          album;
    LnvMediaTextField          album_artist;
    LnvMediaTextField          genre;
    LnvMediaTextField          date;
    LnvMediaTextField          comment;
    uint32_t                   track_number;  /* 0 if absent */
    uint32_t                   track_total;   /* 0 if absent */
    uint32_t                   disc_number;   /* 0 if absent */
    uint32_t                   disc_total;    /* 0 if absent */
    int64_t                    duration_ns;   /* 0 if unknown / chained Ogg (post-trim: Opus pre_skip subtracted) */
    LnvMediaReplayGain         replay_gain;
    const LnvMediaCoverArt    *covers;
    uint32_t                   cover_count;
    const LnvMediaTagPair     *extra_tags;    /* custom tags + 2nd..Nth occurrences of multi-valued structured fields */
    uint32_t                   extra_tag_count;
    bool                       truncated;
    LnvMediaMetaTruncatedFlags truncated_flags;
} LnvMediaMetadataView;

typedef struct LnvMediaMetaReadDesc {
    uint32_t       size;
    LnvMediaLimits limits;       /* zero = inherit source limits */
    bool           skip_covers;  /* true = fast library scan without retaining cover art bytes */
} LnvMediaMetaReadDesc;

LNV_API LnvResult lnv_media_source_read_metadata(LnvMediaSource *source, const LnvMediaMetaReadDesc *desc,
                                                 LnvMediaMetadata **out_meta);
LNV_API LnvResult lnv_media_metadata_view(const LnvMediaMetadata *meta, LnvMediaMetadataView *out_view);
LNV_API void      lnv_media_metadata_destroy(LnvMediaMetadata *meta);
```

- **同字段多值规则**：当同一结构化字段在标签中出现多次时（例如 Vorbis Comment 里多个 `ARTIST` 或多个 `GENRE`、ID3v2 多个同类型文本帧），**第一个非空值**填入对应结构化字段（如 `artist`），其余值按出现顺序保留原键名依次追加进 `extra_tags`（受 `max_tag_entries` 与 `max_text_total_bytes` 约束）。
- **封面类型透传规则**：`LnvMediaCoverArt::type` 直接透传 ID3v2 APIC / FLAC PICTURE 规范定义的全部 `0..20` 共 21 种类型值（常用 4 项提供命名常量，超出 `20` 的非法值归为 `LNV_MEDIA_COVER_OTHER`）。
- **CJK 旧式 8 位编码说明（`ADR-0015` 条件 5）**：当 ID3v2 文本帧声明编码为 `0`（ISO-8859-1）或读取 ID3v1 时，Media 一方面按 Latin-1 转成保证合法的 UTF-8 填入 `utf8`，另一方面保留未经改动的原始字节至 `raw_bytes`/`raw_size` 并置 `is_legacy_8bit = true`。应用（如 Opus）可根据用户选择的曲库代码页（GBK、Shift-JIS、Big5 等）直接重解码 `raw_bytes`，Media 本身不内置大型多字节码表。

#### 3.5 拉取式音频解码器 `LnvMediaAudioDecoder`（格式规则、无缝裁剪与 Windows COM/MF）

```c
typedef uint32_t LnvMediaSeekMode;
#define LNV_MEDIA_SEEK_EXACT 0u /* decode & discard from preceding sync/keyframe (honors Opus pre-roll & encoder delay) */
#define LNV_MEDIA_SEEK_FAST  1u /* jump to nearest packet/frame boundary */

typedef struct LnvMediaAudioDecoderDesc {
    uint32_t       size;
    uint32_t       track_index;       /* default 0 (first audio track) */
    LnvAudioFormat output_format;     /* LNV_AUDIO_FMT_UNKNOWN = track native format (recommended for BITPERFECT);
                                       * or LNV_AUDIO_FMT_F32; or lossless-widening integer format (narrowing -> INVALID_ARGUMENT) */
    uint32_t       output_valid_bits; /* 0 = container full width or track native valid_bits */
} LnvMediaAudioDecoderDesc;

LNV_API LnvResult lnv_media_audio_decoder_create(LnvMediaSource *source, const LnvMediaAudioDecoderDesc *desc,
                                                 LnvMediaAudioDecoder **out_decoder);
LNV_API void      lnv_media_audio_decoder_destroy(LnvMediaAudioDecoder *decoder);
LNV_API LnvResult lnv_media_audio_decoder_spec(const LnvMediaAudioDecoder *decoder, LnvAudioSpec *out_spec);

/**
 * Pull up to `max_frames` interleaved PCM frames in the decoder's `LnvAudioSpec` format into `out_pcm`.
 * Requests > LNV_MEDIA_MAX_READ_FRAMES (65,536) are clamped to 65,536 (short read, LNV_OK).
 * Writes actual frames decoded to `*out_frames_read`; 0 indicates clean EOF.
 */
LNV_API LnvResult lnv_media_audio_decoder_read_frames(LnvMediaAudioDecoder *decoder, void *out_pcm,
                                                      uint32_t max_frames, uint32_t *out_frames_read);

/**
 * Seek to `target_frame` (in source native sample-rate frames, post-trim of encoder delay / Opus pre_skip).
 * Writes actual landed frame index to `*out_actual_frame` (if non-NULL).
 */
LNV_API LnvResult lnv_media_audio_decoder_seek(LnvMediaAudioDecoder *decoder, uint64_t target_frame,
                                               LnvMediaSeekMode mode, uint64_t *out_actual_frame);
```

- **格式直通、24-bit 与禁止整数变窄规则（对接 `RFC-0012` §3.1）**：
  - `output_format == LNV_AUDIO_FMT_UNKNOWN` 时，解码器输出轨道原生整数/浮点格式，例如 16-bit FLAC/WAV 输出 `S16`（`valid_bits = 16`）、24-bit FLAC/ALAC 输出 `S32`（`valid_bits = 24`，MSB 对齐，与 `dr_flac` 原生左移满幅输出及 WASAPI `WAVEFORMATEXTENSIBLE` 一致）、24-bit packed WAV 可输出 `S24_PACKED` 或 `S32`（`valid_bits = 24`），直接匹配 `LnvAudioOutput` 的 `BITPERFECT` 要求；
  - `output_format == LNV_AUDIO_FMT_F32` 时，所有格式（含 MP3/Opus/Vorbis/AAC）直接输出交错 `F32`；
  - **禁止有损整数变窄**：若调用方请求的整数 `output_format`（或 `output_valid_bits`）位宽小于轨道原生整数有效位宽（例如 24-bit FLAC/WAV 请求输出 `LNV_AUDIO_FMT_S16`），`lnv_media_audio_decoder_create` 返回 **`LNV_ERR_INVALID_ARGUMENT`**（允许无损加宽如 16-bit → `S32`（`valid_bits=16`），或任意格式输出 `F32`；带抖动降量化归属音频 DSP 层，不由解码器隐式截断）。
- **无缝播放的编码器延迟（Encoder Delay）与尾部填充（Padding）裁剪规则**：
  - **MP3（Layer 1 `dr_mp3`）**：核对上游 `dr_mp3.h`（`:3395–3403`、`:4336–4354`、`:4609–4613`、`:4762–4773`）实证，`dr_mp3` 已解析 LAME/Xing/Info 头中的 `delayInPCMFrames`（含 +529 解码器延迟）与 `paddingInPCMFrames`（扣 529 解码器延迟），并在 `read`、`seek` 与总帧数计算中自动跳过开头延迟并截断尾部填充；不含 LAME/Xing/Info 头的旧 MP3 无缝信息缺失，按原始解码帧输出。`LnvMediaAudioDecoder` 直接复用该行为并由无缝单测回归验证；
  - **AAC / ALAC（MP4/M4A，Layer 3 平台框架）**：Media 容器解析器统一提取 MP4 `elst`（edit list 的 `media_time` 与 `segment_duration`）及 `ilst` 中的 `----:com.apple.iTunes:iTunSMPB`（`delay`、`padding`、`original_samples`）；优先采用 `iTunSMPB`（不存在时回退 `elst`）。在平台解码器之上按**不重复裁剪**原则校准首尾帧（macOS `ExtAudioFile` 已应用 `elst` 时核验实测偏移、Windows MF 与 Android `MediaCodec` 由 Media 包裹层显式丢弃前 `delay` 帧并按 `original_samples` 截断尾部填充，ALAC 为无损但同样遵循 `elst` 有效长度）；
  - **Opus（Layer 2 `libogg` + `libopus`）**：开头及每次 `EXACT` Seek 跳过 `OpusHead.pre_skip`（48 kHz 采样数，RFC 7845 §4.2），同时在解码至最后一个带 `EOS` 标志的 Ogg 页时，**按该页 `granulepos` 减去已累计输出采样数精确截断尾部填充**（RFC 7845 §4.7）；
  - **FLAC / WAV / Vorbis**：FLAC 与 WAV 无编码器延迟；Vorbis 经 `libvorbis` 按 Ogg 首页/末页 `granulepos` 规范裁剪首尾样本。
- **Windows Layer 3（Media Foundation）COM 与 MF 线程初始化规则**：
  - `LnvMediaAudioDecoder` 与 `lnv_media_audio_caps` 允许在任意线程（含已初始化为 STA 的 UI 线程与 MTA 后台线程）调用；
  - 每次进入 Windows MF 代码路径时，调用 `CoInitializeEx(NULL, COINIT_MULTITHREADED)`：
    - 若返回 `S_OK` 或 `S_FALSE`，在离开作用域（或销毁绑定该线程的 MF 对象）时**严格配对**调用 `CoUninitialize()`；
    - 若返回 **`RPC_E_CHANGED_MODE`**（说明调用线程已处于 STA），视为有效 COM 公寓直接继续使用，且退出时**不调用** `CoUninitialize()`；
  - `MFStartup(MF_VERSION, MFSTARTUP_LITE)` 与 `MFShutdown()` 由 Media 内部受互斥锁保护的进程级原子引用计数配对管理（仅在首个需要 MF 的探测/解码器打开时调用 `MFStartup`，最后一个退出时调用 `MFShutdown`），且 `mfplat.dll` / `mfreadwrite.dll` 仍按 `ADR-0015` 延迟加载（`LoadLibraryW`）。

#### 3.6 与 `LnvAudioStream` 的供流桥接 `LnvMediaAudioFeeder`（仅 `LNV_ENABLE_AUDIO=ON` 编译）

```c
#if defined(LNV_HAS_AUDIO)

typedef uint32_t LnvMediaFeederFlags;
#define LNV_MEDIA_FEEDER_MANUAL 0x1u /* no background thread; caller pumps deterministically via feeder_pump (for offline CI) */

typedef struct LnvMediaAudioFeederDesc {
    uint32_t            size;
    LnvMediaFeederFlags flags;
    uint32_t            decode_chunk_frames; /* 0 = default (2048 frames; clamped <= 65536) */
} LnvMediaAudioFeederDesc;

typedef struct LnvMediaAudioFeederStats {
    uint64_t  total_frames_pushed; /* cumulative frames pushed into LnvAudioStream across gapless tracks */
    uint64_t  current_track_frame; /* decoder's current frame position in active track */
    uint32_t  queued_next_count;   /* 0 or 1 */
    uint32_t  finished_count;      /* number of handed-off old decoders waiting for take_finished */
    bool      seek_pending;        /* true while async seek is still executing on feeder thread */
    bool      reached_eof;         /* true once mark_eos is sent, just before the last frame is heard */
    LnvResult last_decode_error;   /* LNV_OK unless background decode/IO failed (triggers mark_eos after draining buffered PCM) */
} LnvMediaAudioFeederStats;

LNV_API LnvResult lnv_media_audio_feeder_create(LnvContext *ctx, LnvAudioOutput *output, LnvAudioStream stream,
                                                LnvMediaAudioDecoder *decoder, const LnvMediaAudioFeederDesc *desc,
                                                LnvMediaAudioFeeder **out_feeder);
/** Signals stop (and invokes optional reader->cancel on active/queued sources) and joins feeder thread before returning. */
LNV_API void      lnv_media_audio_feeder_destroy(LnvMediaAudioFeeder *feeder);

/**
 * Asynchronous, race-free seek (ZERO decoder IO on [owner-thread]):
 *   1. Takes the feeder mutex, which the feeder thread holds only around a non-blocking write_pcm / mark_eos (microseconds);
 *   2. Calls lnv_audio_stream_seek_reset(output, stream, target_ns) with exact target content timestamp;
 *   3. Posts the seek request to the feeder thread, releases the mutex, signals the feeder condvar, and returns immediately;
 *   4. Feeder thread discards any buffered unwritten PCM, executes LNV_MEDIA_SEEK_EXACT on feeder thread, and resumes pushing.
 * Feeder supports ONLY LNV_MEDIA_SEEK_EXACT so the stream content anchor always equals the landed frame
 * (passing LNV_MEDIA_SEEK_FAST returns LNV_ERR_UNSUPPORTED). Writes target content timestamp to *out_target_ns (if non-NULL).
 * The seek applies to the track that is being heard, not to the one being decoded; see "定位作用于正在听的曲目" below.
 */
LNV_API LnvResult lnv_media_audio_feeder_seek(LnvMediaAudioFeeder *feeder, uint64_t target_frame,
                                              LnvMediaSeekMode mode, int64_t *out_target_ns);

/**
 * Queue a same-spec next decoder for sample-accurate gapless handoff (RFC-0012 §5.3).
 * Does NOT call mark_eos between tracks. Returns LNV_ERR_INVALID_ARGUMENT if next_decoder's LnvAudioSpec differs,
 * or LNV_ERR_BUSY if a next decoder is already queued. The exact handoff boundary is recorded at switch time and
 * returned via lnv_media_audio_feeder_take_finished(). Returns LNV_ERR_PRECONDITION, without taking next_decoder,
 * once the end of the stream is marked (too late in the last track, or after a decode error).
 */
LNV_API LnvResult lnv_media_audio_feeder_queue_next(LnvMediaAudioFeeder *feeder, LnvMediaAudioDecoder *next_decoder);

/**
 * Retrieve the oldest finished (handed-off) decoder that the feeder thread will never touch again, together with the
 * exact handoff boundary in this stream's cumulative content frames / nanoseconds (recorded at the exact moment the
 * feeder switched from the finished track to the next track). The nanoseconds follow seeks: they are on the clock of
 * lnv_audio_stream_position. The frames count everything pushed since create, also across seeks. Caller owns destruction of *out_decoder and its source.
 * Returns LNV_OK if a finished decoder was returned, or LNV_ERR_NOT_FOUND if none is ready.
 */
LNV_API LnvResult lnv_media_audio_feeder_take_finished(LnvMediaAudioFeeder *feeder,
                                                       LnvMediaAudioDecoder **out_decoder,
                                                       uint64_t *out_boundary_frame,
                                                       int64_t *out_boundary_ns);

/** Manual deterministic pump (valid only when LNV_MEDIA_FEEDER_MANUAL is set). */
LNV_API LnvResult lnv_media_audio_feeder_pump(LnvMediaAudioFeeder *feeder, uint32_t max_frames, uint32_t *out_pushed);
LNV_API LnvResult lnv_media_audio_feeder_stats(const LnvMediaAudioFeeder *feeder, LnvMediaAudioFeederStats *out_stats);

#endif /* defined(LNV_HAS_AUDIO) */
```

- **后台供流线程与定时等待规则（已定稿，严禁音频线程唤醒）**：
  - 每个非手动模式 `LnvMediaAudioFeeder` 拥有**一条独立轻线程**（不占用 `LnvJobExecutor`，避免阻塞图片/字形任务）；
  - 因 `RFC-0012` 严禁 `[audio-thread]` 调用任何条件变量/信号量，当 `LnvAudioStream` 环形缓冲满或高水位时，feeder 线程在私有条件变量上执行**定时等待（timed wait）**：等待时长按当前环内剩余已缓冲音频时长的一半计算，并钳位至 **`[2 ms, 20 ms]`**（例如环内剩 100 ms 时睡 20 ms，剩 12 ms 时睡 6 ms，剩 ≤ 4 ms 时睡 2 ms）；
  - **只有 `[owner-thread]`** 在 `feeder_seek`、`feeder_queue_next` 与 `feeder_destroy` 时主动 `signal` 该条件变量以实现毫秒级响应；`[audio-thread]` 永远不触碰任何同步原语。
- **定位作用于正在听的曲目（T5-OPUS-A）**：供流器比声音早 200 ms 以上，曲末时可能已经在解码下一首。`feeder_seek` 用 `lnv_audio_stream_position` 与各曲目的切换点判断用户正在听哪一首，把它重新设为活跃曲目并定位；其后已经提前读过的曲目回到各自开头，仍按原顺序无缝接上（因此它们也必须可定位，否则返回 `LNV_ERR_UNSUPPORTED`）。定位后流的内容时间从这首曲目的开头算起，之前已结束、尚未取回的曲目的 `boundary_ns` 变为 0。如果应用在切换点播出之前就用 `take_finished` 取回了正在听的曲目，供流器已没有它的解码器，定位作用于下一首；因此应用应等 `content_ns >= boundary_ns` 之后再定位，或不提前取回。
- **曲末标记规则（T5-OPUS-A）**：`mark_eos` 之后流不再接受数据，所以当前曲目解码完、又没有排队的下一首时，供流器**不立即** `mark_eos`，而是等环内剩余音频少于“20 ms（供流线程的最长等待）+ 两个设备周期”（且不超过环容量的一半）时才标记。在这之前 `queue_next` 仍按无缝路径接上下一首；标记之后（真正来不及）或发生解码错误之后，`queue_next` 返回 `LNV_ERR_PRECONDITION` 且不接管 `next_decoder`，由应用用新的 feeder 重新开始下一首。`feeder_seek` 会撤销该标记。手动泵模式下由发现剩余不足的那次 `feeder_pump` 调用标记，所以数据推完后仍要继续调用，直到 `reached_eof`。
- **后台解码/IO 错误与 `feeder_destroy` 最坏延迟规则**：
  - **解码/IO 错误处理**：若供流线程在解码或 `reader->read` 时遇到不可恢复错误（非正常 EOF），供流线程立即记录错误码至 `last_decode_error`（仅记首个错误），**停止继续推送（不切往已排队的 `next_decoder`）**，并调用 `lnv_audio_stream_mark_eos` 让环内已缓冲 PCM 平滑播完而无爆音；应用通过 `feeder_stats` 观察 `last_decode_error != LNV_OK` 后决定跳曲或报错；
  - **`feeder_destroy` 最坏情况与取消钩子**：若供流线程正阻塞在一次极慢的自定义 `reader->read`（例如无响应的网络流）中，`lnv_media_audio_feeder_destroy` 必须等待该次 `read` 返回并 join 线程后才能返回。为此 `LnvMediaReader` 提供可选的线程安全、幂等 `cancel(user)` 回调：`feeder_destroy` 置停止标志并唤醒条件变量后，在 join 前于 `[owner-thread]` 调用活跃源与排队源的 `reader->cancel(user)` 以立即打断阻塞读；若应用未提供 `cancel`（`NULL`），则应自行在网络 reader 中设置有限读超时。
- **`LnvMediaAudioFeeder` 与解码器所有权**：`feeder` 仅**借用** `decoder` 与 `next_decoder`，绝不代为销毁；当无缝切换完成后，旧解码器被移入 `finished` 队列并解除 `attached_to_feeder` 标记，应用在 `[owner-thread]` 调用 `lnv_media_audio_feeder_take_finished` 取回旧解码器及精确切换点后安全销毁该解码器及其 `source`；若调用 `feeder_destroy` 时仍有未取回的旧解码器或活跃/排队解码器，`feeder_destroy` 返回后全部解除挂载，由应用统一销毁。

#### 3.7 全部公共函数的 `@thread` / `@ownership` / `@return` 规范汇总表（`01-c-api-conventions.md` §2.4）

| 函数 | `@thread` | `@ownership` | `@return` |
|---|---|---|---|
| `lnv_media_audio_caps` | `any-thread` | 写入调用方 `out_caps[0..max)`；运行时探测 Layer 1–3 | `OK` / `INVALID_ARGUMENT` / `OUT_OF_MEMORY` |
| `lnv_media_source_open_fs` | `any-thread` | 调用方拥有 `*out_source`；借用 `ctx` 与 `fs`（须长于 source 存活且支持在使用线程读） | `OK` / `INVALID_ARGUMENT` / `NOT_FOUND` / `IO` / `INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` |
| `lnv_media_source_open_memory` | `any-thread` | 调用方拥有 `*out_source`；`copy_memory=false` 时调用方保证 `data` 存活至 `destroy` | `OK` / `INVALID_ARGUMENT` / `INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED`（>1 GiB） / `OUT_OF_MEMORY` |
| `lnv_media_source_open_reader` | `any-thread` | 调用方拥有 `*out_source`；销毁时调用 `reader->close(user)`（若非 NULL） | `OK` / `INVALID_ARGUMENT` / `IO` / `INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` |
| `lnv_media_source_destroy` | `any-thread`（单实例非并发） | 释放 `source`（接受 NULL）；前提：无活跃 `LnvMediaAudioDecoder` 挂载其上 | `void` |
| `lnv_media_source_audio_track_count` | `any-thread`（单实例非并发） | 纯只读查询 | `uint32_t`（NULL 返回 0） |
| `lnv_media_source_audio_track_info` | `any-thread`（单实例非并发） | 写入调用方 `*out_info` | `OK` / `INVALID_ARGUMENT` / `NOT_FOUND`（越界 `track_index`） |
| `lnv_media_source_read_metadata` | `any-thread`（单实例非并发） | 调用方拥有 `*out_meta`（与 `source` 生命周期独立）；单项超限跳过置 `truncated` | `OK` / `INVALID_ARGUMENT` / `BUSY`（挂载 feeder 中） / `IO` / `OUT_OF_MEMORY` |
| `lnv_media_metadata_view` | `any-thread`（只读并发安全） | 写入借用指针视图至 `*out_view`，有效至 `lnv_media_metadata_destroy(meta)` | `OK` / `INVALID_ARGUMENT` |
| `lnv_media_metadata_destroy` | `any-thread`（无其他读者时） | 释放 `meta` 及其内 Arena（接受 NULL） | `void` |
| `lnv_media_audio_decoder_create` | `any-thread`（单实例非并发） | 调用方拥有 `*out_decoder`；独占借用 `source`（须先于 `source` 销毁） | `OK` / `INVALID_ARGUMENT`（含整数变窄） / `BUSY` / `NOT_FOUND` / `INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` / `IO` |
| `lnv_media_audio_decoder_destroy` | `any-thread`（单实例非并发） | 释放 `decoder` 并解除对 `source` 占用（接受 NULL）；前提：未挂载在 feeder 上 | `void` |
| `lnv_media_audio_decoder_spec` | `any-thread`（单实例非并发） | 写入调用方 `*out_spec` | `OK` / `INVALID_ARGUMENT` / `BUSY` |
| `lnv_media_audio_decoder_read_frames` | `any-thread`（单实例非并发） | 写入调用方 `out_pcm`；`>65536` 钳位短读；`*out_frames_read==0` 为 EOF | `OK` / `INVALID_ARGUMENT` / `BUSY` / `IO` / `INVALID_DATA` / `OUT_OF_MEMORY` |
| `lnv_media_audio_decoder_seek` | `any-thread`（单实例非并发） | 定位解码器位置，写入 `*out_actual_frame` | `OK` / `INVALID_ARGUMENT` / `BUSY` / `UNSUPPORTED`（不可 seek） / `IO` / `INVALID_DATA` |
| `lnv_media_audio_feeder_create` | `owner-thread`（`LNV_HAS_AUDIO`） | 调用方拥有 `*out_feeder`；独占借用 `decoder`；启动独立轻线程（除非 `MANUAL`） | `OK` / `INVALID_ARGUMENT`（含 spec 不匹配） / `WRONG_THREAD` / `STALE_HANDLE` / `BUSY` / `OUT_OF_MEMORY` |
| `lnv_media_audio_feeder_destroy` | `owner-thread`（`LNV_HAS_AUDIO`） | 通知停止、调用可选 `reader->cancel` 并 join 供流线程后释放 `feeder`（接受 NULL） | `void` |
| `lnv_media_audio_feeder_seek` | `owner-thread`（`LNV_HAS_AUDIO`） | 异步无 IO：持锁 → `seek_reset(target_ns)` → 投递精确 seek 至供流线程立即返回 | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `UNSUPPORTED`（`FAST` 或不可 seek） |
| `lnv_media_audio_feeder_queue_next` | `owner-thread`（`LNV_HAS_AUDIO`） | 借用 `next_decoder` 做同格式无缝续播（spec 不同返回 `INVALID_ARGUMENT`）；流尾已标记时返回 `PRECONDITION` 且不接管；已有一首在排队，或 16 首放完的还没有取回时返回 `BUSY` | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `BUSY` / `PRECONDITION` |
| `lnv_media_audio_feeder_take_finished` | `owner-thread`（`LNV_HAS_AUDIO`） | 返回已切换完毕的旧解码器及实际切换点（stream content 帧/ns），由调用方销毁 | `OK` / `NOT_FOUND` / `INVALID_ARGUMENT` / `WRONG_THREAD` |
| `lnv_media_audio_feeder_pump` | `owner-thread`（`LNV_HAS_AUDIO`） | 手动拉取并写入 `LnvAudioStream`（仅 `LNV_MEDIA_FEEDER_MANUAL`） | `OK` / `PRECONDITION` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `IO` / `INVALID_DATA` |
| `lnv_media_audio_feeder_stats` | `owner-thread`（`LNV_HAS_AUDIO`） | 写入调用方 `*out_stats`（原子快照，非阻塞） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` |

---

## 兼容性与独立编译解耦

- **全新可选模块**：受 `LNV_ENABLE_MEDIA` 门控（默认可关），`LNV_MEDIA_CODEC_OPUS` / `LNV_MEDIA_CODEC_VORBIS` / `LNV_MEDIA_PLATFORM` 仅在 `LNV_ENABLE_MEDIA=ON` 时生效；Phase 3 不提供 `LNV_MEDIA_FFMPEG` 开关；
- **开 `MEDIA`、关 `AUDIO` 独立构建支持**：`LnvMediaSource`、`LnvMediaMetadata`、`LnvMediaAudioDecoder` 仅包含 `include/lunivect/audio.h` 的纯值类型定义，**零符号链接依赖 `Lunivect::Audio`**；`LnvMediaAudioFeeder` 单独置于 `src/media/audio_feeder.c`，仅在 `LNV_ENABLE_AUDIO=ON` 时编入 `lunivect_media` 并链接 `Lunivect::Audio`（公共头中以 `#if defined(LNV_HAS_AUDIO)` 包裹）。仅需曲库元数据扫描或离线解码的应用可开 `LNV_ENABLE_MEDIA=ON` + `LNV_ENABLE_AUDIO=OFF` 零音频依赖编译；
- **模块依赖图零新增边**：`tools/checks/modules.json` 已声明 `media -> [audio, gpu]`；`Media` 不依赖 `Image` / `Platform` / `UI`；
- **Phase 4–5 前向兼容**：`LnvMediaTrackKind`、`LnvMediaSource` 与 `LnvMediaReader` 直接承载后续视频/字幕轨道扩展，无需破坏 Phase 3 任何结构体布局（全部描述结构含 `uint32_t size`）。

---

## 测试计划（在 `T3-MED-01` / `T3-VAL-01` 执行）

1. **五种开源格式解码与无缝裁剪逐样本验证**：
   - 合成/许可清晰测试样本（WAV S16/S24/S32/F32/RF64 模拟 > 4 GiB 源、FLAC 16/24-bit、MP3 含 LAME/Xing delay+padding、Ogg Opus 含 `pre_skip` + 末页 `granulepos` 裁剪 + `output_gain` 默认生效、Ogg Vorbis）逐样本核对解码 PCM 与 `LnvAudioSpec`（含 24-bit FLAC → `S32` + `valid_bits=24` 直通、24-bit → `S16` 整数变窄返回 `LNV_ERR_INVALID_ARGUMENT`）；
   - **两首首尾相接的 MP3（带 LAME/Xing 头）与两首首尾相接的 AAC（带 `iTunSMPB` / `elst`）逐样本连续无缝播放测试**（验证编码器延迟与尾部填充被精确裁剪、衔接点无零值缺口与爆音）；
   - **Windows STA + MTA 线程并发测试**：在已 `CoInitializeEx(COINIT_APARTMENTTHREADED)` 的 STA 线程与 MTA 线程上调用 Layer 3 MF 解码与 `lnv_media_audio_caps`，验证 `RPC_E_CHANGED_MODE` 容忍与 `MFStartup`/`MFShutdown` 引用计数平衡。
2. **元数据解析单测**：
   - ID3v2.2/2.3/2.4（含 synchsafe、unsynchronisation、UTF-16 BOM/BE、UTF-8、编码 0 原始字节保留 + `is_legacy_8bit = true`）、ID3v1 回退、FLAC Vorbis Comment + `PICTURE`、Ogg Vorbis/Opus（含串接 Ogg → `duration_ns == 0`、`is_chained_ogg == true` 与 Opus `pre_skip` 扣减）、MP4 `moov/udta/meta/ilst` + `covr` + ReplayGain；
   - **多值字段与 21 种封面类型单测**：多条 `ARTIST` 首条入 `artist`、其余按序入 `extra_tags`；封面类型 `0..20` 全部原样透传（`>20` 归 `0`）；
   - **全部边界超限单测（恰好超限 1 字节/1 单位）**：验证音频参数（0 声道/0 采样率 → `INVALID_DATA`、9 声道 / 4 kHz / 768 kHz → `UNSUPPORTED`、超帧数/溢出 → `LIMIT_EXCEEDED`）、`read_frames(100000)` 短读返回 `65536` 且 `LNV_OK`、元数据各项超限仅跳过并置对应 `truncated_flags` 返回 `LNV_OK`、20 MiB 模拟超大 ID3v2 跳过后音频正常播放。
3. **1,000 次随机异步 Seek、无缝 `take_finished`、错误传播与 `cancel` 测试**：
   - 在离线 `LnvAudioOutput` + `LnvMediaAudioFeeder`（手动泵模式与后台定时等待线程模式 + Linux TSan）上验证：1,000 次随机异步 `feeder_seek` 属主线程零 IO 且零帧丢失（`LNV_MEDIA_SEEK_FAST` 返回 `UNSUPPORTED`）；同格式两曲无缝衔接后经 `take_finished` 取回旧解码器及精确切换点（含未知总帧数流）；模拟后台读错误停止推送并调用 `mark_eos`、于 `last_decode_error` 上报；模拟阻塞读经 `reader->cancel` 立即解除并安全 `feeder_destroy`；解码器挂载期间直接调用触发 Debug 断言 / `LNV_ERR_BUSY`。
4. **9 个 libFuzzer 目标（CI 60 s 冒烟）**：`fuzz_media_{wav,flac,mp3,ogg_opus,ogg_vorbis}` 与 `fuzz_media_meta_{id3,flac,ogg,mp4}`。
5. **独立配置与零链接门禁**：
   - 三桌面平台 `LNV_ENABLE_MEDIA=OFF` CI 任务通过链接器 map 文件验证零 Media/解码器目标文件（`ON` 构建 `--expect-present` 反证）；
   - 独立配置验证 `LNV_ENABLE_MEDIA=ON` + `LNV_ENABLE_AUDIO=OFF` 正常编译链接（不编译 `audio_feeder.c`、零 `Lunivect::Audio` 符号依赖）。

---

## 审定记录（2026-12-09，Claude）

1. **未决问题 1（Feeder 线程模型与等待机制）**：采纳每活跃 feeder 一条独立轻线程（不占 `LnvJobExecutor`）+ `LNV_MEDIA_FEEDER_MANUAL`；因音频实时线程禁用同步原语，环满时 feeder 线程采用**定时等待**（原定 `clamp(buffered_ms / 2, 2 ms, 20 ms)`；**2026-12-22 PR #411 勘误**：为防止 40 ms `LOW_LATENCY` 缓冲欠载，改为 `clamp(min(ring_ms / 4, chunk_ms / 2), 2 ms, 20 ms)`，Windows 下并改用高精度可等待定时器避免 `SleepConditionVariableSRW` 约 15.6 ms 多睡），仅属主线程在 `seek`/`queue_next`/`destroy` 时通过条件变量/事件主动唤醒，音频线程永远不发信号（已登记 `DECISIONS.md`）。
2. **未决问题 2（无缝切换旧解码器交接与边界回报）**：采纳 `lnv_media_audio_feeder_take_finished(feeder, &out_decoder, &out_boundary_frame, &out_boundary_ns)`，同时从 `queue_next` 删去边界输出参数，改为在真实切换时刻按流 content 时间记录并通过 `take_finished` 返回，旧解码器及源由应用销毁（已登记 `DECISIONS.md`）。
3. **其余 10 项审查修订**：异步零 IO `feeder_seek`（仅 `EXACT`）、`LnvMediaReader`/`LnvFileSystem`/挂载独占线程规则、后台解码错误转 `mark_eos` + `reader->cancel` 取消钩子、MP3（`dr_mp3` 源码实核）/AAC（`iTunSMPB`/`elst`）/Opus（`pre_skip` + 末页 `granulepos`）无缝裁剪、Windows COM/MF STA 容忍与 `MFStartup` 引用计数、Opus `output_gain` 默认生效与 `R128_*` 基准、禁止整数变窄（返回 `INVALID_ARGUMENT`）、`audio_feeder.c` 独立 TU 支持 `MEDIA=ON` + `AUDIO=OFF`、多值字段进 `extra_tags` 与 21 种封面类型原样透传。
