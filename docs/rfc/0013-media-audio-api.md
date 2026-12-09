# RFC-0013: Media 模块音频解码、元数据解析与流桥接公共 API

- 状态：Draft（2026-12-09，待 Claude 审定；获批前不修改公共头文件与实现代码）
- 作者：Neon
- 审查者：待 Claude 审定
- 关联任务 / ADR / RFC：`T3-RFC-02`、`T3-DEP-01`、`T3-MED-01`、`T3-VAL-01`；`ADR-0008`、`ADR-0013`（Accepted）、`ADR-0014`（Accepted）、`ADR-0015`（Accepted，Media 音频四层边界、自研元数据、输入上限与零链接验证）；`RFC-0012`（Accepted，Audio 公共 API）；`docs/multimedia/03-media.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`

---

## 动机

`ADR-0015` 已确定 Media 音频部分的全部架构决策：
- **四层解码边界**：Layer 1 独立 `dr_libs`（WAV 含 RF64 / FLAC / MP3）→ Layer 2 可选 `xiph`（Ogg Opus / Vorbis）→ Layer 3 平台媒体框架（Win MF 延迟加载、macOS `AudioFileOpenWithCallbacks` + `ExtAudioFileWrapAudioFileID`、Android API 28+ 自定义数据源与 API 26–27 仅 fd 路径，能力一律运行时探测）→ Layer 4 动态 FFmpeg 留待 Phase 4–5（Phase 3 不提供 `LNV_MEDIA_FFMPEG` 开关）；
- **纯 C17 自研只读元数据解析器**：覆盖 ID3v2/v1（保留编码 0 / ID3v1 原始字节与旧式 8 位标志）、FLAC、Ogg（串接流时长报告 `0`、Opus 减 `pre-skip`）、MP4 atoms，且**不引入 TagLib、不强依赖 `Image` 模块**；
- **严格不可信输入上限与两类确定性结果**：音频流参数损坏/不支持/超限按唯一错误码失败；元数据单项超限仅跳过并置 `truncated = true` 返回 `LNV_OK`；流式源不设 4 GiB 上限以保留 RF64 > 4 GiB 支持；`read_frames > 65,536` 拉取式短读；
- **关闭 `LNV_ENABLE_MEDIA=OFF` 时零链接**：三桌面平台独立 `OFF` CI 任务通过链接器 map 文件与动态依赖表双重核验。

在 `T3-MED-01` 开工前，本 RFC 冻结 `include/lunivect/media.h` 的 Phase 3 音频子集公共 C17/C++17 API（标 `@stability experimental`），并保持对 Phase 4–5 视频解码与 `LnvMediaPlayer` 的前向兼容。依 `tools/checks/modules.json`，`Lunivect::Media` 允许依赖 `Lunivect::Audio` 与 `Lunivect::GPU`（不依赖 `Image` / `Platform` / `UI`），因此本 API 直接复用 `include/lunivect/audio.h` 的 `LnvAudioSpec` / `LnvAudioFormat` / `LnvAudioOutput` / `LnvAudioStream`，避免重复定义样本格式。

---

## 范围

| 部分 | 本 RFC（Phase 3） | 延后 / 归属他处 |
|---|---|---|
| `LnvMediaReader` 抽象（文件/`LnvFileSystem`、内存、自定义读回调 + 可选 OS fd） | 完整定义 | — |
| 运行时能力探测 `lnv_media_audio_caps`（Layer 1–3 实测结果） | 完整定义 | — |
| `LnvMediaSource`（魔数嗅探、轨道枚举、前向兼容轨道种类枚举） | 完整定义 | 视频/字幕解码留 Phase 4–5 |
| `LnvMediaMetadata`（自研只读标签、CJK 旧式 8 位原始字节、ReplayGain、封面原始字节、`truncated` 位掩码） | 完整定义 | 标签写回非目标 |
| `LnvMediaAudioDecoder`（拉取式解码、精确/快速 Seek、`BITPERFECT` 整数输出、65,536 帧短读） | 完整定义 | — |
| `LnvMediaAudioFeeder`（与 `LnvAudioStream` 桥接：背压供流、无竞态 Seek、同格式无缝续播、离线手动泵模式） | 完整定义 | — |
| 视频轨道硬解、GPU 零拷贝 `LnvVideoFrame`、字幕、`LnvMediaPlayer`、Layer 4 动态 FFmpeg | 仅预留枚举与句柄标签段 `0x68–0x6F` | Phase 4–5（后续 RFC） |

---

## 详细设计

### 一、对象、句柄标签预留与线程模型

#### 1.1 系统对象与句柄标签预留

```c
#include <lunivect/core.h>
#include <lunivect/audio.h> /* reuses LnvAudioSpec, LnvAudioFormat, LnvAudioOutput, LnvAudioStream */

typedef struct LnvMediaSource       LnvMediaSource;       /* system object: opened container/stream + reader */
typedef struct LnvMediaMetadata     LnvMediaMetadata;     /* immutable metadata arena snapshot; owned by caller */
typedef struct LnvMediaAudioDecoder LnvMediaAudioDecoder; /* system object: stateful pull-based PCM decoder */
typedef struct LnvMediaAudioFeeder  LnvMediaAudioFeeder;  /* system object: decoder -> LnvAudioStream bridge */

/* Handle tag partition inside 0x68..0x6F (07-memory-and-lifetime.md §1, split in RFC-0012):
 *   Phase 3 audio-only Media uses opaque pointers for long-lived system objects above.
 *   Tags 0x68..0x6F are reserved for Phase 4+ Media entity handles (e.g. video frame / subtitle):
 *     0x69 = LNV_HANDLE_TAG_MEDIA_VIDEO_FRAME (reserved, Phase 4)
 *     0x6A = LNV_HANDLE_TAG_MEDIA_SUBTITLE    (reserved, Phase 4)
 */
```

- **零全局可变状态（`ADR-0007`）**：所有创建与查询函数均显式接收 `LnvContext *ctx`（或父对象指针），全部堆分配经 `ctx` 的线程安全 `LnvAllocator`，错误信息写入调用线程的每线程错误槽。
- **对象归属与并发规则**：
  - `LnvMediaSource` 持有底层 `LnvMediaReader` 读游标：**同一 `LnvMediaSource` 同时最多挂载 1 个活跃 `LnvMediaAudioDecoder`**（若已有活跃解码器，再次 `decoder_create` 返回 `LNV_ERR_BUSY`）；`decoder` 借用 `source`，必须在销毁 `source` 前先销毁 `decoder`（Debug 断言检出提前销毁 `source`）；
  - `LnvMediaSource` 与 `LnvMediaAudioDecoder` 支持在任意后台解码线程创建、读取与销毁（**单实例不可并发调用**，见 §1.2）；
  - `LnvMediaMetadata` 构造完成后**不可变**，与 `source` 解耦（销毁 `source` 后 `metadata` 仍有效），可跨线程只读共享，直至调用方执行 `lnv_media_metadata_destroy`；
  - `LnvMediaAudioFeeder` 负责将解码线程与 `LnvAudioStream` 对接：其控制接口在 `LnvAudioOutput` 所属 `[owner-thread]` 调用，内部工作线程严格作为该 `LnvAudioStream` 的唯一 `[feeder-thread]`；`lnv_media_audio_feeder_destroy` 会先停止并 join 内部线程再返回，保证调用方随后调用 `lnv_audio_stream_destroy` 满足 `RFC-0012` §1.1 的 `feeder_in_flight == 0` 前提。

#### 1.2 线程归属表

| 线程类别 | 允许调用的接口 | 约束 |
|---|---|---|
| **`[any-thread]`（单实例非并发）** | `lnv_media_audio_caps`、`lnv_media_source_open_*`、`lnv_media_source_destroy`、`lnv_media_source_track_*`、`lnv_media_source_read_metadata`、`lnv_media_audio_decoder_*` | `ctx` 的 `LnvAllocator` 线程安全；同一 `source`/`decoder` 实例不可多线程同时调用 |
| **`[any-thread]`（只读并发安全）** | `lnv_media_metadata_view`、`lnv_media_metadata_destroy`（无其他读者时） | 元数据快照不可变 |
| **`[owner-thread]`**（与目标 `LnvAudioOutput` 同属主线程） | `lnv_media_audio_feeder_*` 全部控制函数（`create`/`destroy`/`seek`/`queue_next`/`stats`/`pump`） | Debug 断言属主线程，违规返回 `LNV_ERR_WRONG_THREAD` |
| **`[audio-thread]`** | **严禁调用任何 `lnv_media_*` 函数** | Media 全部属于非实时路径 |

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

### 三、完整 C API 声明草案（`include/lunivect/media.h`）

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
    uint64_t             total_frames;         /* 0 if unknown / unseekable / chained Ogg (Opus: pre_skip subtracted) */
    int64_t              duration_ns;          /* 0 if unknown / unseekable / chained Ogg */
    uint32_t             bitrate_bps;          /* 0 if unknown */
    uint32_t             opus_pre_skip;        /* OpusHead.pre_skip samples (0 for non-Opus) */
    int16_t              opus_output_gain_q8;  /* OpusHead.output_gain in Q7.8 dB (0 for non-Opus) */
    bool                 is_seekable;
    bool                 is_chained_ogg;       /* true if chained Ogg detected -> total_frames/duration_ns == 0 */
    bool                 is_bitperfect_capable;/* true if native integer PCM output without lossy float round-trip */
    char                 container_name[16];   /* e.g. "wav", "rf64", "flac", "mp3", "ogg", "mp4" */
} LnvMediaAudioTrackInfo;

LNV_API uint32_t  lnv_media_source_audio_track_count(const LnvMediaSource *source);
LNV_API LnvResult lnv_media_source_audio_track_info(const LnvMediaSource *source, uint32_t track_index,
                                                    LnvMediaAudioTrackInfo *out_info);
```

#### 3.4 只读元数据接口（含 CJK 旧式 8 位原始字节与 `truncated` 位掩码）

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
#define LNV_MEDIA_COVER_OTHER        0u
#define LNV_MEDIA_COVER_FRONT        3u /* aligns with ID3v2 APIC / FLAC PICTURE standard values */
#define LNV_MEDIA_COVER_BACK         4u
#define LNV_MEDIA_COVER_ARTIST       8u

typedef struct LnvMediaCoverArt {
    LnvMediaCoverType type;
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
    float r128_track_gain_db;
    bool  has_r128_album_gain;
    float r128_album_gain_db;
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
    int64_t                    duration_ns;   /* 0 if unknown / chained Ogg (Opus: pre_skip subtracted) */
    LnvMediaReplayGain         replay_gain;
    const LnvMediaCoverArt    *covers;
    uint32_t                   cover_count;
    const LnvMediaTagPair     *extra_tags;    /* e.g. TXXX / custom Vorbis comments */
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

- **CJK 旧式 8 位编码说明（`ADR-0015` 条件 5）**：当 ID3v2 文本帧声明编码为 `0`（ISO-8859-1）或读取 ID3v1 时，Media 一方面按 Latin-1 转成保证合法的 UTF-8 填入 `utf8`，另一方面保留未经改动的原始字节至 `raw_bytes`/`raw_size` 并置 `is_legacy_8bit = true`。应用（如 Opus）可根据用户选择的曲库代码页（GBK、Shift-JIS、Big5 等）直接重解码 `raw_bytes`，Media 本身不内置大型多字节码表。

#### 3.5 拉取式音频解码器 `LnvMediaAudioDecoder`

```c
typedef uint32_t LnvMediaSeekMode;
#define LNV_MEDIA_SEEK_EXACT 0u /* decode & discard from preceding sync/keyframe (honors Opus pre-roll & MP3 delay) */
#define LNV_MEDIA_SEEK_FAST  1u /* jump to nearest packet/frame boundary */

typedef struct LnvMediaAudioDecoderDesc {
    uint32_t       size;
    uint32_t       track_index;       /* default 0 (first audio track) */
    LnvAudioFormat output_format;     /* LNV_AUDIO_FMT_UNKNOWN = track native format (recommended for BITPERFECT); or F32/S16/S32 */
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
 * Seek to `target_frame` (in source native sample-rate frames, post-Opus-pre-skip).
 * Writes actual landed frame index to `*out_actual_frame` (if non-NULL).
 */
LNV_API LnvResult lnv_media_audio_decoder_seek(LnvMediaAudioDecoder *decoder, uint64_t target_frame,
                                               LnvMediaSeekMode mode, uint64_t *out_actual_frame);
```

- **格式直通与 24-bit 规则（对接 `RFC-0012` §3.1）**：
  - `output_format == LNV_AUDIO_FMT_UNKNOWN` 时，解码器输出轨道原生整数/浮点格式，例如 16-bit FLAC/WAV 输出 `S16`（`valid_bits = 16`）、24-bit FLAC/ALAC 输出 `S32`（`valid_bits = 24`，MSB 对齐，与 `dr_flac` 原生左移满幅输出及 WASAPI `WAVEFORMATEXTENSIBLE` 一致）、24-bit packed WAV 可输出 `S24_PACKED` 或 `S32` (`valid_bits = 24`)，直接匹配 `LnvAudioOutput` 的 `BITPERFECT` 要求；
  - `output_format == LNV_AUDIO_FMT_F32` 时，所有格式（含 MP3/Opus/Vorbis/AAC）直接输出交错 `F32`，零额外中间拷贝。

#### 3.6 与 `LnvAudioStream` 的供流桥接 `LnvMediaAudioFeeder`

```c
typedef uint32_t LnvMediaFeederFlags;
#define LNV_MEDIA_FEEDER_MANUAL 0x1u /* no background thread; caller pumps deterministically via feeder_pump (for offline CI) */

typedef struct LnvMediaAudioFeederDesc {
    uint32_t            size;
    LnvMediaFeederFlags flags;
    uint32_t            decode_chunk_frames; /* 0 = default (2048 frames; clamped <= 65536) */
} LnvMediaAudioFeederDesc;

typedef struct LnvMediaFeederStats {
    uint64_t total_frames_pushed; /* cumulative frames pushed into LnvAudioStream across gapless tracks */
    uint64_t current_track_frame; /* decoder's current frame position in active track */
    uint32_t queued_next_count;   /* 0 or 1 */
    bool     reached_eof;         /* true after active track (and queued next) drained and mark_eos sent */
    LnvResult last_decode_error;  /* LNV_OK unless background decode hit IO/corrupt data */
} LnvMediaFeederStats;

LNV_API LnvResult lnv_media_audio_feeder_create(LnvContext *ctx, LnvAudioOutput *output, LnvAudioStream stream,
                                                LnvMediaAudioDecoder *decoder, const LnvMediaAudioFeederDesc *desc,
                                                LnvMediaAudioFeeder **out_feeder);
/** Stops and joins the feeder thread before returning, so caller may immediately call lnv_audio_stream_destroy. */
LNV_API void      lnv_media_audio_feeder_destroy(LnvMediaAudioFeeder *feeder);

/**
 * Race-free seek: pauses feeder thread, seeks decoder, calls lnv_audio_stream_seek_reset(output, stream, actual_ns),
 * then resumes feeder pushing from new position (RFC-0012 §2.2).
 */
LNV_API LnvResult lnv_media_audio_feeder_seek(LnvMediaAudioFeeder *feeder, uint64_t target_frame,
                                              LnvMediaSeekMode mode, int64_t *out_actual_ns);

/**
 * Queue a same-spec next decoder for sample-accurate gapless handoff (RFC-0012 §5.3).
 * Does NOT call mark_eos between tracks. Returns LNV_ERR_INVALID_ARGUMENT if next_decoder's LnvAudioSpec differs,
 * or LNV_ERR_BUSY if a next decoder is already queued.
 */
LNV_API LnvResult lnv_media_audio_feeder_queue_next(LnvMediaAudioFeeder *feeder, LnvMediaAudioDecoder *next_decoder,
                                                    uint64_t *out_boundary_frame, int64_t *out_boundary_ns);

/** Manual deterministic pump (valid only when LNV_MEDIA_FEEDER_MANUAL is set). */
LNV_API LnvResult lnv_media_audio_feeder_pump(LnvMediaAudioFeeder *feeder, uint32_t max_frames, uint32_t *out_pushed);
LNV_API LnvResult lnv_media_audio_feeder_stats(const LnvMediaAudioFeeder *feeder, LnvMediaFeederStats *out_stats);
```

- **`LnvMediaAudioFeeder` 与解码器所有权**：`feeder` 仅**借用** `decoder`（及通过 `queue_next` 挂接的 `next_decoder`），不接管销毁权；调用方须在 `lnv_media_audio_feeder_destroy`（或通过 `stats` 确认 `queued_next_count` 从 1 变为 0 表示旧解码器已切换完毕）之后再销毁对应 `decoder` 与 `source`（详见 §未决问题 #2）。

#### 3.7 全部公共函数的 `@thread` / `@ownership` / `@return` 规范汇总表（`01-c-api-conventions.md` §2.4）

| 函数 | `@thread` | `@ownership` | `@return` |
|---|---|---|---|
| `lnv_media_audio_caps` | `any-thread` | 写入调用方 `out_caps[0..max)`；运行时探测 Layer 1–3 | `OK` / `INVALID_ARGUMENT` / `OUT_OF_MEMORY` |
| `lnv_media_source_open_fs` | `any-thread` | 调用方拥有 `*out_source`；借用 `ctx` 与 `fs`（须长于 source 存活） | `OK` / `INVALID_ARGUMENT` / `NOT_FOUND` / `IO` / `INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` |
| `lnv_media_source_open_memory` | `any-thread` | 调用方拥有 `*out_source`；`copy_memory=false` 时调用方保证 `data` 存活至 `destroy` | `OK` / `INVALID_ARGUMENT` / `INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED`（>1 GiB） / `OUT_OF_MEMORY` |
| `lnv_media_source_open_reader` | `any-thread` | 调用方拥有 `*out_source`；销毁时调用 `reader->close(user)`（若非 NULL） | `OK` / `INVALID_ARGUMENT` / `IO` / `INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` |
| `lnv_media_source_destroy` | `any-thread`（单实例非并发） | 释放 `source`（接受 NULL）；前提：无活跃 `LnvMediaAudioDecoder` 挂载其上 | `void` |
| `lnv_media_source_audio_track_count` | `any-thread`（单实例非并发） | 纯只读查询 | `uint32_t`（NULL 返回 0） |
| `lnv_media_source_audio_track_info` | `any-thread`（单实例非并发） | 写入调用方 `*out_info` | `OK` / `INVALID_ARGUMENT` / `NOT_FOUND`（越界 `track_index`） |
| `lnv_media_source_read_metadata` | `any-thread`（单实例非并发） | 调用方拥有 `*out_meta`（与 `source` 生命周期独立）；单项超限跳过置 `truncated` | `OK` / `INVALID_ARGUMENT` / `IO` / `OUT_OF_MEMORY` |
| `lnv_media_metadata_view` | `any-thread`（只读并发安全） | 写入借用指针视图至 `*out_view`，有效至 `lnv_media_metadata_destroy(meta)` | `OK` / `INVALID_ARGUMENT` |
| `lnv_media_metadata_destroy` | `any-thread`（无其他读者时） | 释放 `meta` 及其内 Arena（接受 NULL） | `void` |
| `lnv_media_audio_decoder_create` | `any-thread`（单实例非并发） | 调用方拥有 `*out_decoder`；独占借用 `source`（须先于 `source` 销毁） | `OK` / `INVALID_ARGUMENT` / `BUSY`（同 source 已有解码器） / `NOT_FOUND` / `INVALID_DATA` / `UNSUPPORTED` / `LIMIT_EXCEEDED` / `OUT_OF_MEMORY` / `IO` |
| `lnv_media_audio_decoder_destroy` | `any-thread`（单实例非并发） | 释放 `decoder` 并解除对 `source` 的占用（接受 NULL） | `void` |
| `lnv_media_audio_decoder_spec` | `any-thread`（单实例非并发） | 写入调用方 `*out_spec` | `OK` / `INVALID_ARGUMENT` |
| `lnv_media_audio_decoder_read_frames` | `any-thread`（单实例非并发） | 写入调用方 `out_pcm`；`>65536` 钳位短读；`*out_frames_read==0` 为 EOF | `OK` / `INVALID_ARGUMENT` / `IO` / `INVALID_DATA` / `OUT_OF_MEMORY` |
| `lnv_media_audio_decoder_seek` | `any-thread`（单实例非并发） | 定位解码器位置，写入 `*out_actual_frame` | `OK` / `INVALID_ARGUMENT` / `UNSUPPORTED`（不可 seek） / `IO` / `INVALID_DATA` |
| `lnv_media_audio_feeder_create` | `owner-thread` | 调用方拥有 `*out_feeder`；借用 `output`/`stream`/`decoder`；启动内部供流线程（除非 `MANUAL`） | `OK` / `INVALID_ARGUMENT`（含 spec 不匹配） / `WRONG_THREAD` / `STALE_HANDLE` / `OUT_OF_MEMORY` |
| `lnv_media_audio_feeder_destroy` | `owner-thread` | 停止并 join 内部供流线程后释放 `feeder`（接受 NULL），保障安全销毁 `stream` | `void` |
| `lnv_media_audio_feeder_seek` | `owner-thread` | 暂停供流线程 → seek 解码器 → `lnv_audio_stream_seek_reset` → 恢复供流 | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `UNSUPPORTED` / `IO` / `INVALID_DATA` / `BUSY` |
| `lnv_media_audio_feeder_queue_next` | `owner-thread` | 借用 `next_decoder` 做同格式无缝续播（spec 不同返回 `INVALID_ARGUMENT`） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `BUSY` |
| `lnv_media_audio_feeder_pump` | `owner-thread` | 手动拉取并写入 `LnvAudioStream`（仅 `LNV_MEDIA_FEEDER_MANUAL`） | `OK` / `PRECONDITION` / `INVALID_ARGUMENT` / `WRONG_THREAD` / `IO` / `INVALID_DATA` |
| `lnv_media_audio_feeder_stats` | `owner-thread` | 写入调用方 `*out_stats`（原子快照，非阻塞） | `OK` / `INVALID_ARGUMENT` / `WRONG_THREAD` |

---

## 兼容性

- **全新可选模块**：受 `LNV_ENABLE_MEDIA` 门控（默认可关），`LNV_MEDIA_CODEC_OPUS` / `LNV_MEDIA_CODEC_VORBIS` / `LNV_MEDIA_PLATFORM` 仅在 `LNV_ENABLE_MEDIA=ON` 时生效；Phase 3 不提供 `LNV_MEDIA_FFMPEG` 开关；
- **模块依赖图零新增边**：`tools/checks/modules.json` 已声明 `media -> [audio, gpu]`；`Media` 不依赖 `Image` / `Platform` / `UI`；
- **Phase 4–5 前向兼容**：`LnvMediaTrackKind`、`LnvMediaSource` 与 `LnvMediaReader` 直接承载后续视频/字幕轨道扩展，无需破坏 Phase 3 任何结构体布局（全部描述结构含 `uint32_t size`）。

---

## 测试计划（获批后在 `T3-MED-01` / `T3-VAL-01` 执行）

1. **五种开源格式解码逐样本验证**：合成/许可清晰测试样本（WAV S16/S24/S32/F32/RF64 模拟 > 4 GiB 源、FLAC 16/24-bit、MP3、Ogg Opus 含 `pre_skip`、Ogg Vorbis）逐样本核对解码 PCM 与 `LnvAudioSpec`（含 24-bit FLAC → `S32` + `valid_bits=24` 直通）。
2. **元数据解析单测**：
   - ID3v2.2/2.3/2.4（含 synchsafe、unsynchronisation、UTF-16 BOM/BE、UTF-8、编码 0 原始字节保留 + `is_legacy_8bit = true`）、ID3v1 回退、FLAC Vorbis Comment + `PICTURE`、Ogg Vorbis/Opus（含串接 Ogg → `duration_ns == 0`、`is_chained_ogg == true` 与 Opus `pre_skip` 扣减）、MP4 `moov/udta/meta/ilst` + `covr` + ReplayGain；
   - **全部边界超限单测（恰好超限 1 字节/1 单位）**：验证音频参数（0 声道/0 采样率 → `INVALID_DATA`、9 声道 / 4 kHz / 768 kHz → `UNSUPPORTED`、超帧数/溢出 → `LIMIT_EXCEEDED`）、`read_frames(100000)` 短读返回 `65536` 且 `LNV_OK`、元数据各项超限仅跳过并置对应 `truncated_flags` 返回 `LNV_OK`、20 MiB 模拟超大 ID3v2 跳过后音频正常播放。
3. **1,000 次随机精确 Seek 与无缝桥接测试**：在离线 `LnvAudioOutput` + `LnvMediaAudioFeeder`（手动泵模式与后台线程模式 + Linux TSan）上验证 1,000 次随机 Seek 零帧丢失、同格式两曲无缝衔接逐样本连续、`feeder_destroy` 后立即 `stream_destroy` 触发零 Debug 断言。
4. **9 个 libFuzzer 目标（CI 60 s 冒烟）**：`fuzz_media_{wav,flac,mp3,ogg_opus,ogg_vorbis}` 与 `fuzz_media_meta_{id3,flac,ogg,mp4}`。
5. **三桌面平台 `MEDIA=OFF` 链接器 map 零链接检查**（`ADR-0015` §四）：Windows / Linux / macOS 独立 `OFF` CI 任务通过 `check_media_zero_link.py`，`ON` 构建通过 `--expect-present` 反证。

---

## 未决问题（请 Claude 决定）

1. **`LnvMediaAudioFeeder` 的后台供流线程应采用每活跃 feeder 独立轻线程，还是复用 Core 的 `LnvJobExecutor`？**
   - Neon 建议：采用**每活跃 feeder 一条独立线程**（配条件变量在音频环满时挂起，仅在需要补帧或收到 Seek/销毁信号时唤醒），外加 `LNV_MEDIA_FEEDER_MANUAL` 供离线确定性测试。理由：文件/网络 IO 与背压等待可能长期阻塞，放在 `LnvJobExecutor` 线程池会饿死图片解码与字形光栅化任务；播放器同时活跃的音轨通常仅 1–2 条，独立线程开销极低且生命周期清晰。
2. **`LnvMediaAudioFeeder::queue_next` 切到下一首后，如何安全通知应用销毁已播完的旧 `LnvMediaAudioDecoder` 与旧 `LnvMediaSource`？**
   - Neon 建议：在 `LnvMediaAudioFeederDesc` 中增加一个可选的**所有权交接标志**，或新增 `lnv_media_audio_feeder_take_finished(feeder, &out_decoder)`（在 `[owner-thread]` 返回已切换完毕、不再被供流线程访问的旧解码器指针，由应用安全销毁），避免应用靠轮询 `queued_next_count` 猜测旧解码器是否已完全退出供流线程。请确认是否采纳 `lnv_media_audio_feeder_take_finished`。
