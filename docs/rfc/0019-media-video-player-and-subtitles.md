# RFC-0019: Media 视频解码、GPU 零拷贝、`LnvMediaPlayer`、字幕与 `VideoView` 公共 API（扩展 RFC-0013）

- 状态：**Accepted（2026-12-10，Claude）**
- 作者：Neon
- 审查者：Claude
- 关联任务 / ADR / RFC：`T4-RFC-04`、`T4-MED-02`、`T4-MED-03`、`T4-MED-04`、`T4-VAL-03`、`T4-BENCH-04`；前置规范 `docs/adr/0008-media-backends.md`（Accepted，PR #127）、`docs/adr/0017-lsp-subtitles-pak-and-game2d-deps.md`（Accepted，PR #133）、`docs/rfc/0013-media-audio-api.md`（Accepted）、`docs/rfc/0012-audio-api.md`（Accepted）、`docs/rfc/0001-gpu-rhi-api.md`、`docs/rfc/0007-render2d-api.md`、`docs/rfc/0011-ui-core-api.md`、`docs/multimedia/03-media.md`、`docs/architecture/07-memory-and-lifetime.md`、`docs/architecture/08-threading.md`

---

## 动机

`ADR-0008`（Accepted，基于 `PoC-9` 实测）与 `ADR-0017`（Accepted）已锁定 Phase 4 视频与字幕子系统的全部架构边界：

1. **后端分层与软解基线（`ADR-0008` §七）**：
   - 平台默认后端：Windows Media Foundation（`IMFSourceReader` + `IMFDXGIDeviceManager`）、macOS AVFoundation + VideoToolbox（`VTDecompressionSession`）、Android NDK `AMediaExtractor` + `AMediaCodec`；
   - 跨三桌面/Android 统一免专利软件回退与 Linux 无 FFmpeg 基线：内置纯 C `dav1d 1.5.5`（`LNV_MEDIA_CODEC_AV1`，`n_threads <= min(4, 核数)` 一次建好、`max_frame_delay = 1`）+ 自研 IVF / MP4（`av01`）解封装子集（WebM 延后至 `TD-021`）；
   - `LNV_MEDIA_FFMPEG`（默认 `OFF`）仅允许运行时动态加载应用开发者自备 LGPL FFmpeg 共享库，不分发二进制；
   - `LNV_ENABLE_MEDIA=OFF` 时保持严格零链接守卫（三桌面链接器 map + 导入表双重核验）。
2. **同 API 零拷贝矩阵（`ADR-0008` OQ-2）**：
   - Phase 4 仅实现同图形 API 零拷贝：Windows MF × D3D11（显存内 `CopySubresourceRegion` 至 1 切片可采样 `DXGI_FORMAT_NV12`/`P010` 中转纹理 → R8/RG8 或 R16/RG16 双 SRV，规避 `PoC-9` 实测的解码池无 `D3D11_BIND_SHADER_RESOURCE` 限制）、macOS VideoToolbox × Metal（`CVMetalTextureCache`）、Android `AMediaCodec` × Vulkan（`AHardwareBuffer`，API 28+）；
   - 其余组合（含 Windows MF × Vulkan `TD-022`、WARP/软解回退、`dav1d` AV1 纯 C 软解）一律经 CPU 平面上传至常规 `LnvGpuTexture`；
   - 严禁将任何 MF / VideoToolbox / MediaCodec / `AHardwareBuffer` 平台头文件泄漏进 `gpu.h` 或 `render2d.h`。
3. **字幕与模块边界（`ADR-0017` OQ-2）**：
   - Phase 4 仅内置自研受限 SRT + WebVTT 字幕解析器（文件 ≤ 4 MiB、单条 ≤ 4 KiB、≤ 65,536 条、白名单 `<b><i><u>` + 颜色，忽略其余标签，ASS/SSA 与 `libass` 延后）；
   - **强制模块边界**：字幕解析归 `Lunivect::Media`，排版与绘制归调用方（`VideoView`），`Lunivect::Media` 绝不依赖 `Lunivect::Text`、`Lunivect::UI` 或 `Lunivect::Animation`；同时 `Lunivect::UI` 绝不依赖 `Lunivect::Media`（保障 `LNV_ENABLE_MEDIA=OFF` 零链接）。

本 RFC 在零新增 `tools/checks/modules.json` 依赖边的前提下，完整定义 `gpu.h`（及后端互操作头）、`render2d.h`、`media.h`、`ui.h` 与可选内联桥接 `media_ui.h` 的 Phase 4 公共 C17/C++17 API（全部 `@stability experimental`）。

---

## 范围

| 模块 / 头文件 | 本 RFC（Phase 4）增补 | 延后 / 非目标 |
|---|---|---|
| `include/lunivect/gpu.h`、`gpu_d3d11.h`、`gpu_vulkan.h` | 新增 `LNV_GPU_FORMAT_R16_UNORM` / `RG16_UNORM`；共享 POD YUV 像素布局与色彩空间枚举；D3D11 NV12/P010 单切片平面导入与 Android Vulkan `AHardwareBuffer` 平面导入 | Windows MF × Vulkan 跨 API 外部内存（`TD-022`）；HDR10 交换链直通与色调映射（Phase 6+） |
| `include/lunivect/render2d.h` | 新增内置 YUV→RGB 一等绘制原语 `lnv_canvas_draw_yuv`（2 平面 `NV12`/`P010` + 3 平面 `I420`/`I420_10LE`/`I422`/`I444`，BT.601/709/2020，有限/全范围，原生参与圆角 SDF 裁剪/图层/sRGB 线性化） | Lanczos / 双三次高质量缩放着色器（可后续作为 `LnvCanvasSampling` 扩展） |
| `include/lunivect/media.h` | 视频编解码枚举与 `dav1d` 层；运行时视频能力查询 `lnv_media_video_caps`；`LnvMediaSource` 视频/字幕轨道枚举；拉取式 `LnvMediaVideoDecoder` 与不可变引用计数 `LnvMediaVideoFrame`；SRT/WebVTT 字幕解析器 `LnvMediaSubtitleTrack`；音画同步播放器 `LnvMediaPlayer`（快/精/拖动预览 Seek、0.25×–4.0× 速率、轨道切换、GPU 设备丢失暂停与重建、内存裁剪、手动确定性步进） | 视频编码/导出；网络流协议（HLS/DASH/RTSP）；WebM 解封装（`TD-021`）；ASS/SSA 与 `libass`；独立低权限解码进程（1.x 后） |
| `metadata/widgets/VideoView.json`、`include/lunivect/ui.h`、`ui_widgets.h` | 纯 `Render2D`+`Text` 驱动的 `VideoView` 控件（零 Media 依赖，参与布局/圆角裁剪/缩放模式/字幕排版缓存），及 `lnv_video_view_set_frame` / `lnv_video_view_set_subtitle` | 内置播放控制条皮肤（由应用或 `.lnvl` 组合现有 `Button`/`Slider` 搭建） |
| `include/lunivect/media_ui.h` | 可选纯头文件 `LNV_INLINE` 同步助手 `lnv_media_player_sync_video_view`（仅同时包含 `media.h` 与 `ui.h` 时使用，零新库目标、零模块依赖边） | — |

---

## 详细设计

### 一、模块依赖图与对象/线程模型

#### 1.1 零新增依赖边验证（`tools/checks/modules.json` 保持不变）

```
Lunivect::Core
   ├── Lunivect::GPU      (新增 R16/RG16_UNORM、POD YUV 色彩元数据、D3D11/Android AHB 平面导入)
   │      ├── Lunivect::Render2D (新增 lnv_canvas_draw_yuv 内置着色器；零 Media 依赖)
   │      │      └── Lunivect::UI (新增 VideoView 控件与纯 Render2D/Text 喂帧/字幕接口；零 Media 依赖)
   │      └── Lunivect::Media (依赖 [audio, gpu] 不变；新增视频解码、LnvMediaPlayer、SRT/WebVTT 解析；零 Text/UI/Animation 依赖)
   └── Lunivect::Audio    (不变；LnvMediaPlayer 经现有 LnvAudioStream + LnvAudioDsp STRETCH 驱动)
```

- `LNV_ENABLE_MEDIA=OFF` 时，`Lunivect::Media` 不构建也不被任何目标链接；`VideoView` 仍存在于 `Lunivect::UI` 中，仅依赖 `Render2D` 与 `Text`，可在无 Media 构建下用合成 YUV `LnvGpuTexture` 完成布局与 Golden 测试；
- Storyboard 背景联动（`T4-VAL-03`）由应用层读取 `LnvMediaPosition`（`content_ns` + `generation`）并喂给 `lnv_timeline_sync_clock`（`RFC-0016`），`Media` 不依赖 `Animation`。

#### 1.2 对象分类与所有权

```c
/* Opaque system objects & immutable assets in include/lunivect/media.h (extends RFC-0013 §1.1): */
typedef struct LnvMediaVideoDecoder  LnvMediaVideoDecoder;  /* system object: pull-based video decoder */
typedef struct LnvMediaVideoFrame    LnvMediaVideoFrame;    /* immutable atomic ref-counted decoded frame (retain/release) */
typedef struct LnvMediaSubtitleTrack LnvMediaSubtitleTrack; /* immutable arena-backed parsed SRT/WebVTT track (destroy) */
typedef struct LnvMediaPlayer        LnvMediaPlayer;        /* system object: A/V synchronized playback engine */
```

- **对象形式说明（遵循 `07-memory-and-lifetime.md` §1–§2，见 OQ-2）**：
  - `LnvMediaVideoDecoder` 与 `LnvMediaPlayer` 为长寿系统对象，采用不透明指针；
  - `LnvMediaVideoFrame` 为不可变解码帧快照（类比 `LnvImage *`），采用原子引用计数（`lnv_media_video_frame_retain` / `lnv_media_video_frame_release`）：引用归零时将底层 CPU 平面缓冲归还帧池，或把 GPU 解码表面排入属主线程延迟回收；
  - `LnvMediaSubtitleTrack` 为解析后不可变只读资产（类比 `LnvMediaMetadata *`），与来源 `LnvMediaSource` 完全解耦，支持多线程并发只读查询，由调用方以 `lnv_media_subtitle_destroy` 释放；
  - 句柄标签段 `0x68–0x6F` 保持保留（若 OQ-2 选方案 B，则启用 `LNV_HANDLE_TAG_MEDIA_VIDEO_FRAME = 0x69u` 与 `LNV_HANDLE_TAG_MEDIA_SUBTITLE = 0x6Au`）。
- **`LnvMediaSource` 独占规则扩展（兼容 `RFC-0013` §1.1）**：
  - 单个 `LnvMediaSource` 仅持有 1 个底层读游标，同一时刻只能挂载以下三者之一：① 1 个 `LnvMediaAudioDecoder`；② 1 个 `LnvMediaVideoDecoder`；③ 1 个 `LnvMediaPlayer`（内部负责统一解封装并分发音/视频压缩包，避免双解码器竞争同一读游标）。违反时返回 `LNV_ERR_BUSY`。

#### 1.3 线程归属矩阵

| 线程类别 | 允许调用的接口 | 硬性约束 |
|---|---|---|
| **`[any-thread]`（无状态/只读并发安全）** | `lnv_media_video_caps`、`lnv_media_video_caps_list`、`lnv_media_subtitle_open_*`、`lnv_media_subtitle_cue_*`、`lnv_media_subtitle_query`、`lnv_media_video_frame_retain`/`release`/`info`/`map_cpu` | `LnvMediaSubtitleTrack` 与 `LnvMediaVideoFrame` 不可变；`gpu` 参数非 NULL 时 `lnv_media_video_caps` 须在 GPU `[owner-thread]` 调用 |
| **`[any-thread]`（单实例非并发）** | `lnv_media_source_video_track_*`、`lnv_media_source_subtitle_track_*`；CPU 模式（`gpu == NULL`）下的 `lnv_media_video_decoder_*` | 挂载到 `LnvMediaPlayer` 后禁止外部直接操作 `source`（Debug 断言 / Release 返回 `LNV_ERR_BUSY`） |
| **`[owner-thread]`**（与 `gpu`、`audio_output` 同属主线程） | GPU 模式（`gpu != NULL`）的 `lnv_media_video_decoder_*`、`lnv_media_video_frame_acquire_gpu`；全部 `lnv_media_player_*` 控制与取帧函数；`lnv_gpu_texture_import_*`、`lnv_canvas_draw_yuv`、`lnv_video_view_*` | `LnvMediaPlayer` 属主线程接口**绝不做阻塞文件/解码 IO**；违规线程调用返回 `LNV_ERR_WRONG_THREAD` |
| **`[media-worker]`**（播放器内部读/解码线程，非手动模式） | 仅内部解封装、音频/视频解码与写 `LnvAudioStream` 环；**严禁调用任何 `LnvGpuDevice` / RHI 函数** | `dav1d` 内部线程数 `<= min(4, 核数)` 且创建时一次建好；Windows MF 入口/出口按 `RFC-0013` §3.5 各自配对 `CoInitializeEx(COINIT_MULTITHREADED)` 与 `MFStartup`/`MFShutdown`；Windows D3D11 DXVA 并发解码须满足 §1.4 的 `ID3D10Multithread` 保护契约 |
| **`media-next`**（播放器内部，`RFC-0036` §3.2，非手动模式） | 只打开排队的下一首、定位并预读一块，做完就退出；只碰这一首的 `source` 和解码器 | 工作线程启动它；`source` 交还应用之前先等它退出 |
| **`[audio-thread]`** | **严禁调用任何 `lnv_media_*` 函数；严禁向播放器发条件变量/信号量信号** | 延续 `RFC-0013` 定时等待背压机制，保障音频实时线程零锁零阻塞 |

#### 1.4 Windows D3D11 多线程保护契约（仅针对 D3D11）

当 `LnvMediaPlayer` 或 `LnvMediaVideoDecoder` 绑定 D3D11 `LnvGpuDevice` 并开启 `MF_SOURCE_READER_D3D_MANAGER` 硬件零拷贝时，MF 的 DXVA 解码会在 `[media-worker]` 线程上访问同一 `ID3D11Device` 及其即时上下文的视频上下文，而 UI / 渲染 `[owner-thread]` 同时使用该设备的即时上下文渲染。D3D11 即时上下文默认非线程安全，必须遵守以下四条硬性规则：

1. **Lunivect 自建 D3D11 设备：始终开启多线程保护（选定方案与理由）**：
   - D3D11 后端在 `lnv_gpu_device_create` 与 `lnv_gpu_device_recover` 创建设备后，**始终**向设备查询 `ID3D10Multithread` 并调用 `SetMultithreadProtected(TRUE)`（不向后端无关的 `LnvGpuDeviceDesc::flags` 新增 D3D11 专属位）；
   - **理由**：① 保持 `gpu.h` 公共描述符后端无关，避免独立使用 `LnvGpuDevice`（非 `LnvApp`）的调用方或测试因遗漏选项而静默退回 CPU 上传；② 未竞争状态下 `ID3D10Multithread` 仅为单把用户态 Win32 `CRITICAL_SECTION`（约 10–20 ns/次 D3D11 API 调用），典型 Render2D 单帧 50–200 次调用总开销约 2–4 µs，相对 60–240 Hz 帧预算可忽略。
2. **嵌入式宿主导入的 D3D11 设备：绝不代开，未开则退回 CPU 上传**：
   - 对于经 `lnv_gpu_device_import_d3d11` / `restore_d3d11` 传入的宿主设备，Lunivect **严禁**替宿主调用 `SetMultithreadProtected(TRUE)`；
   - Media 在初始化 D3D11 硬件零拷贝前通过 `ID3D10Multithread::GetMultithreadProtected()` 查询：若返回 `FALSE`，则自动退回 CPU 上传路径（软件/系统内存解码输出 + `lnv_gpu_texture_update`），上报新增回退原因 `LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD` 并发送 `LNV_MEDIA_EVENT_HW_FALLBACK_TO_SW`。
3. **工作线程职责隔离**：
   - `[media-worker]` 仅执行 MF 解码，**绝不**调用任何 `LnvGpuDevice` / RHI 接口；向 1 切片可采样中转纹理执行 `CopySubresourceRegion` 仅在 `[owner-thread]` 的 `lnv_media_player_acquire_frame` 内完成。
4. **平台适用范围**：
   - 本节多线程保护契约**仅针对 Windows D3D11**；macOS VideoToolbox 与 Android `AMediaCodec` 均在系统自有上下文中解码，零拷贝纹理导入（`CVMetalTextureCache` / `AHardwareBuffer`）严格在 GPU `[owner-thread]` 完成，不存在共享非线程安全即时上下文的问题。

---

### 二、GPU 与 Render2D 最小增补（严格对齐 `ADR-0008` 零拷贝矩阵）

#### 2.1 `include/lunivect/gpu.h` 增补

1. **新增 16 位归一化单/双通道格式**（用于 P010 与 10-bit I420 平面）：

```c
#define LNV_GPU_FORMAT_R16_UNORM  14u /* 2 BPP, 1 channel, filterable, non-sRGB */
#define LNV_GPU_FORMAT_RG16_UNORM 15u /* 4 BPP, 2 channels, filterable, non-sRGB */
#define LNV_GPU_FORMAT_COUNT      16u
```

后端映射：
- D3D11：`DXGI_FORMAT_R16_UNORM` / `DXGI_FORMAT_R16G16_UNORM`（Feature Level 11_0 必选）；
- Vulkan：`VK_FORMAT_R16_UNORM` / `VK_FORMAT_R16G16_UNORM`（若设备不支持 `SAMPLED_IMAGE_FILTER_LINEAR_BIT`，`LnvGpuCaps` 如实上报，Media 回退 8-bit 输出）；
- Metal：`MTLPixelFormatR16Unorm` / `MTLPixelFormatRG16Unorm`（`MTLGPUFamilyMac2` / `Apple4` 必选）。

2. **共享 POD YUV 像素布局与色彩空间元数据**（纯值类型，零平台/媒体头文件依赖）：

```c
typedef uint32_t LnvYuvPixelLayout;
#define LNV_YUV_LAYOUT_NONE      0u
#define LNV_YUV_LAYOUT_NV12      1u /* 2 planes: Y (R8_UNORM), UV interleaved (RG8_UNORM, 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_P010      2u /* 2 planes: Y (R16_UNORM, top 10 bits), UV (RG16_UNORM, top 10 bits, 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_I420      3u /* 3 planes: Y, U, V (R8_UNORM; U/V 1/2 x 1/2) */
#define LNV_YUV_LAYOUT_I420_10LE 4u /* 3 planes: Y, U, V (R16_UNORM, low 10 bits [0..1023], e.g. dav1d 10-bit) */
#define LNV_YUV_LAYOUT_I422      5u /* 3 planes: Y, U, V (R8_UNORM; U/V 1/2 x 1) */
#define LNV_YUV_LAYOUT_I444      6u /* 3 planes: Y, U, V (R8_UNORM; U/V 1 x 1) */
#define LNV_YUV_LAYOUT_RGBA8     7u /* 1 plane: RGBA8_UNORM / BGRA8_UNORM passthrough */

typedef uint32_t LnvColorMatrix;
#define LNV_COLOR_MATRIX_UNKNOWN    0u /* inferred: >= 720p (w>=1280 || h>=720) -> BT709, else BT601 */
#define LNV_COLOR_MATRIX_BT601      1u /* ITU-R BT.601 (SD) */
#define LNV_COLOR_MATRIX_BT709      2u /* ITU-R BT.709 (HD) */
#define LNV_COLOR_MATRIX_BT2020_NCL 3u /* ITU-R BT.2020 non-constant luminance */

typedef uint32_t LnvColorRange;
#define LNV_COLOR_RANGE_UNKNOWN 0u /* inferred -> LIMITED */
#define LNV_COLOR_RANGE_LIMITED 1u /* studio/video swing: Y [16..235], C [16..240] (8-bit); scaled for 10-bit */
#define LNV_COLOR_RANGE_FULL    2u /* PC/full swing: [0..255] / [0..1023] */

typedef uint32_t LnvColorTransfer;
#define LNV_COLOR_TRANSFER_UNKNOWN  0u /* inferred -> SDR_SRGB */
#define LNV_COLOR_TRANSFER_SDR_SRGB 1u /* BT.709 / sRGB / BT.1886 SDR */
#define LNV_COLOR_TRANSFER_PQ       2u /* SMPTE ST 2084 (HDR10; metadata preserved, tonemap Phase 6+) */
#define LNV_COLOR_TRANSFER_HLG      3u /* ARIB STD-B67 (metadata preserved, Phase 6+) */

typedef struct LnvYuvColorSpace {
    LnvColorMatrix   matrix;
    LnvColorRange    range;
    LnvColorTransfer transfer;
    bool             matrix_inferred; /* true when stream lacked VUI/colr metadata (03-media.md §6) */
    bool             range_inferred;
} LnvYuvColorSpace;

/**
 * Shared POD descriptor of a multi-plane YUV (or single-plane RGBA) video frame residing in
 * LnvGpuTexture handles. Placed in gpu.h so Media (deps: [audio, gpu]), Render2D (deps: [gpu]),
 * and UI (deps: [render2d, ...]) share the exact same type with ZERO new modules.json edges.
 */
typedef struct LnvGpuYuvFrame {
    uint32_t          size;        /* = sizeof(LnvGpuYuvFrame) */
    LnvGpuTexture     planes[3];   /* NV12/P010: [0]=Y,[1]=UV,[2]={0}; I420*: [0]=Y,[1]=U,[2]=V; RGBA8: [0]=tex */
    uint32_t          plane_count; /* 1 (RGBA8), 2 (NV12/P010), or 3 (I420/I420_10LE/I422/I444) */
    LnvYuvPixelLayout layout;
    LnvYuvColorSpace  color_space;
    uint32_t          width;       /* visible luma width in pixels (cropping alignment padding) */
    uint32_t          height;      /* visible luma height in pixels */
    uint32_t          src_x;       /* source crop origin in pixels (0,0,0,0 = full [0,0,width,height]) */
    uint32_t          src_y;
    uint32_t          src_width;
    uint32_t          src_height;
} LnvGpuYuvFrame;
```

- **10-bit 位对齐不变量**：`P010` 将 10-bit 样本置于 `uint16_t` 高 10 位（采样归一化值已落在 `[0, 1]`）；`dav1d` 10-bit `I420_10LE` 将 10-bit 样本置于 `uint16_t` 低 10 位（`[0..1023]`），着色器对 `I420_10LE` 乘以 `65535.0 / 1023.0` 归一化，避免 CPU 逐像素移位拷贝。

#### 2.2 `include/lunivect/gpu_d3d11.h` 增补（Windows MF × D3D11 零拷贝）

```c
typedef struct LnvGpuD3D11TexturePlaneImport {
    uint32_t                size;        /* = sizeof(LnvGpuD3D11TexturePlaneImport) */
    struct ID3D11Texture2D *texture;     /* borrowed 1-slice NV12 or P010 texture with D3D11_BIND_SHADER_RESOURCE */
    LnvGpuFormat            view_format; /* plane 0: R8_UNORM (NV12) or R16_UNORM (P010);
                                          * plane 1: RG8_UNORM (NV12) or RG16_UNORM (P010) */
    uint32_t                plane_index; /* 0 (luma Y) or 1 (interleaved chroma UV) */
    const char             *debug_name;  /* optional, copied */
} LnvGpuD3D11TexturePlaneImport;

/**
 * Import one shader-resource plane view (Y or UV) of a single-slice D3D11 NV12 or P010 texture
 * belonging to `device` as a SAMPLED LnvGpuTexture (ADR-0008, PoC-9).
 * The source texture MUST have ArraySize == 1, SampleDesc.Count == 1, and D3D11_BIND_SHADER_RESOURCE.
 * Destroy with lnv_gpu_texture_destroy BEFORE calling lnv_gpu_device_recover / restore_d3d11.
 *
 * @thread owner-thread
 * @ownership AddRefs `import->texture` until retirement after lnv_gpu_texture_destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_texture_import_d3d11_plane(LnvGpuDevice *device,
                                                     const LnvGpuD3D11TexturePlaneImport *import,
                                                     LnvGpuTexture *out_texture);
```

- 与 `PoC-9` 实测严格一致：MF 解码器输出的 DPB 数组纹理（无 `D3D11_BIND_SHADER_RESOURCE`）先在 Media 内部经 `ID3D11DeviceContext::CopySubresourceRegion`（纯 GPU 显存拷贝，0 CPU 往返）拷贝至 Media 持有的 1 切片 `DXGI_FORMAT_NV12`/`P010`（`D3D11_BIND_SHADER_RESOURCE`）中转纹理，再以 `lnv_gpu_texture_import_d3d11_plane` 分别导出 `plane_index = 0` 与 `plane_index = 1` 两个 `LnvGpuTexture` 句柄。

#### 2.3 `include/lunivect/gpu_metal.h`（macOS VideoToolbox × Metal）

- **无需新增函数**：`CVMetalTextureCacheCreateTextureFromImage` 已直接产出两张独立的 2D 单平面 `id<MTLTexture>`（`R8Unorm`/`R16Unorm` 与 `RG8Unorm`/`RG16Unorm`），现有 `lnv_gpu_texture_import_metal` 在支持 `R16_UNORM`/`RG16_UNORM` 后即可直接零拷贝导入。

#### 2.4 `include/lunivect/gpu_vulkan.h` 增补（Android `AMediaCodec` × Vulkan）

```c
typedef struct LnvGpuVulkanAhbPlaneImport {
    uint32_t     size;             /* = sizeof(LnvGpuVulkanAhbPlaneImport) */
    void        *ahardware_buffer; /* borrowed AHardwareBuffer* (Android API 28+); retained via AHardwareBuffer_acquire */
    LnvGpuFormat view_format;      /* plane 0: R8_UNORM / R16_UNORM; plane 1: RG8_UNORM / RG16_UNORM */
    uint32_t     plane_index;      /* 0 (Y) or 1 (UV) */
    const char  *debug_name;       /* optional, copied */
    uint32_t     crop_x, crop_y;   /* 2026-12-31: the part that is a picture, in pixels of plane 0 (even numbers) */
    uint32_t     width, height;    /* its size; 0 = the whole buffer */
} LnvGpuVulkanAhbPlaneImport;

/**
 * Import one planar shader-sampled view of an Android AHardwareBuffer (API 28+) into a Vulkan
 * LnvGpuDevice via VK_ANDROID_external_memory_android_hardware_buffer (ADR-0008).
 * Returns LNV_ERR_UNSUPPORTED on non-Android platforms, non-Vulkan devices, when the device lacks
 * support for AHardwareBuffer (LnvGpuCaps::external_texture_nv12 == false), or when it cannot read the
 * format of the buffer (caller falls back to CPU upload).
 *
 * @thread owner-thread
 * @ownership Retains `ahardware_buffer` until GPU retirement after lnv_gpu_texture_destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_DEVICE_LOST, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_gpu_texture_import_vulkan_ahb_plane(LnvGpuDevice *device,
                                                          const LnvGpuVulkanAhbPlaneImport *import,
                                                          LnvGpuTexture *out_texture);
```

- **厂商自己的格式（2026-12-31 补，`KI-2172`）**：真机上的解码器给的几乎都是它（`VK_FORMAT_UNDEFINED` 加 `externalFormat`），原来写的“返回 `LNV_ERR_UNSUPPORTED`”等于在高通手机上没有零拷贝。改成由后端用 `VkSamplerYcbcrConversion`（`RGB_IDENTITY`，不换算）读，在下一次提交的开头把那个平面画进一张普通纹理：多一次显卡里的拷贝，不经过 CPU。只取缓冲的一部分时也走这条路。缓冲在用到这张纹理的帧完成以前不能被写，所以 `AImage` 要留到那时才还。
- 按 `ADR-0008` OQ-2，本 RFC **不**在 `gpu_vulkan.h` 新增 Win32 外部内存导入接口（留 `TD-022`）；非 Android 平台编译时该函数存在并固定返回 `LNV_ERR_UNSUPPORTED`，不引入 `<android/hardware_buffer.h>`。

#### 2.5 `include/lunivect/render2d.h` 增补（内置 YUV→RGB 绘制原语，见 OQ-4）

```c
/**
 * Draw a YUV (or single-plane RGBA) video frame into `dst` (DIP) using Render2D's built-in
 * color-conversion shader (BT.601 / BT.709 / BT.2020, limited/full range, SDR sRGB->linear on
 * _SRGB / RGBA16_FLOAT targets). Respects transform, scissor, rounded-rect SDF clip, R8 path
 * clip masks, layers, opacity, and blend mode automatically.
 *
 * @thread owner-thread
 * @ownership Borrows `frame` for the call and `frame->planes[0..plane_count-1]` for the GPU frame.
 * @return void (errors recorded on canvas sticky error state).
 * @stability experimental
 */
LNV_API void lnv_canvas_draw_yuv(LnvCanvas *canvas, const LnvGpuYuvFrame *frame,
                                 LnvRect dst, LnvColor8 tint, LnvCanvasSampling sampling);
```

- **色度边缘防渗色**：着色器按 `src_x/src_y/src_width/src_height`（全 0 时默认 `[0, 0, width, height]`）除以各平面实际纹理尺寸计算 UV 夹紧边界（内缩 0.5 纹素），避免解码器 16/64 像素对齐填充区在双线性采样下向可见边缘渗绿线。

---

### 三、Media 视频编解码、能力查询与拉取式解码器（`include/lunivect/media.h`）

#### 3.1 新增编解码枚举、分层与不可信输入上限

```c
/* Video codecs (100..199; 8..99 reserved for future audio codecs) */
#define LNV_MEDIA_CODEC_AV1    100u
#define LNV_MEDIA_CODEC_H264   101u
#define LNV_MEDIA_CODEC_HEVC   102u
#define LNV_MEDIA_CODEC_VP9    103u
#define LNV_MEDIA_CODEC_VP8    104u

/* Subtitle codecs (200..299) */
#define LNV_MEDIA_CODEC_SRT    200u
#define LNV_MEDIA_CODEC_WEBVTT 201u

/* Backend layer addition (extends LnvMediaBackendLayer) */
#define LNV_MEDIA_LAYER_BUILTIN_DAV1D 5u /* built-in pure-C dav1d 1.5.5 (AV1, ADR-0008) */

/* Video & subtitle untrusted input hard limits (03-media.md §10, ADR-0017 §3) */
#define LNV_MEDIA_MAX_VIDEO_WIDTH             8192u
#define LNV_MEDIA_MAX_VIDEO_HEIGHT            8192u
#define LNV_MEDIA_MAX_TRACKS                  64u
#define LNV_MEDIA_MAX_VIDEO_PACKET_BYTES      (32u * 1024u * 1024u)  /* 32 MiB single compressed frame */
#define LNV_MEDIA_DEFAULT_PACKET_QUEUE_BYTES  (64u * 1024u * 1024u)  /* 64 MiB default demux buffer */
#define LNV_MEDIA_DEFAULT_PACKET_QUEUE_NS     2000000000LL           /* 2 s default demux buffer */
#define LNV_MEDIA_DEFAULT_VIDEO_FRAME_QUEUE   4u                     /* default decoded video ring */
#define LNV_MEDIA_MAX_VIDEO_FRAME_QUEUE       16u
#define LNV_MEDIA_DEFAULT_SCRUB_THROTTLE_NS   50000000LL             /* 50 ms scrub preview throttle */
#define LNV_MEDIA_DEFAULT_MEMORY_BUDGET_BYTES (128u * 1024u * 1024u) /* 128 MiB player budget */
#define LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES     (4u * 1024u * 1024u)   /* 4 MiB subtitle file */
#define LNV_MEDIA_MAX_SUBTITLE_CUE_BYTES      (4u * 1024u)           /* 4 KiB per cue UTF-8 */
#define LNV_MEDIA_MAX_SUBTITLE_CUES           65536u
#define LNV_MEDIA_MAX_SUBTITLE_SPANS_PER_CUE  64u
#define LNV_MEDIA_MAX_SUBTITLE_TAG_DEPTH      16u
```

- **确定性错误码规则（与 `RFC-0013` §二一致）**：
  - 视频宽度或高度 `== 0` → `LNV_ERR_INVALID_DATA`；单边 `> 8192`、总像素 `> 8192 × 4320 = 35,389,440`（8K UHD 横/竖屏像素上限，解封装器打开阶段与解码器一致拒绝）或像素/缓冲字节溢出 → `LNV_ERR_LIMIT_EXCEEDED`；
  - 容器总轨道数 `> 64`（`LNV_MEDIA_MAX_TRACKS`）→ **仅记录前 64 条轨道，其余静默忽略**，并在 `LnvMediaSourceInfo::tracks_truncated` 中报告 `true`（返回 `LNV_OK`）；查询或选择超出已记录范围的轨道索引一律返回 `LNV_ERR_NOT_FOUND`；
  - 单个压缩视频包 `> 32 MiB` → `LNV_ERR_LIMIT_EXCEEDED`；
  - 字幕文件 `> 4 MiB` → `LNV_ERR_LIMIT_EXCEEDED`；单条字幕文本超 `4 KiB`、单条样式片段超 `64`、嵌套深度超 `16` 或总条数超 `65,536` 时，跳过/截断超限部分并在 `LnvMediaSubtitleTrackInfo` 中置 `truncated = true` 与位掩码，返回 `LNV_OK`。

#### 3.2 运行时视频能力查询

```c
typedef struct LnvMediaVideoCapsQuery {
    uint32_t      size;      /* = sizeof(LnvMediaVideoCapsQuery) */
    LnvMediaCodec codec;     /* LNV_MEDIA_CODEC_AV1 / H264 / HEVC / VP9 / VP8 */
    uint32_t      width;     /* 0 = probe codec baseline (e.g. 1920) */
    uint32_t      height;    /* 0 = probe codec baseline (e.g. 1080) */
    uint32_t      bit_depth; /* 0 or 8 = 8-bit; 10 = 10-bit */
} LnvMediaVideoCapsQuery;

typedef struct LnvMediaVideoCaps {
    LnvMediaCodec        codec;
    LnvMediaBackendLayer preferred_layer;    /* NONE if unsupported */
    bool                 hardware_supported; /* runtime-probed with `gpu` (false if gpu == NULL) */
    bool                 software_supported; /* runtime-probed (platform SW, dav1d, or dynamic FFmpeg) */
    bool                 zero_copy_supported;/* true iff ADR-0008 same-API zero-copy applies for `gpu` */
    uint32_t             max_width;          /* 0 if unknown/unsupported */
    uint32_t             max_height;
    uint32_t             max_bit_depth;      /* 8 or 10 */
    char                 detail[64];         /* e.g. "mf-d3d11-dxva", "dav1d-1.5.5-c", "vt-metal", "unavailable" */
} LnvMediaVideoCaps;

/**
 * Runtime-probe video decode capability for a specific codec/resolution/bit-depth.
 * If `gpu` is non-NULL, MUST be called on `gpu`'s owner thread and probes same-API HW + zero-copy
 * (on Windows: ID3D11VideoDevice::GetVideoDecoderProfile + MFT existence, never MFT_ENUM_FLAG_HARDWARE alone).
 * If `gpu` is NULL, may be called on any thread (`hardware_supported` and `zero_copy_supported` are false).
 *
 * @thread owner-thread of `gpu` if `gpu != NULL`; otherwise any-thread
 * @ownership Writes into caller-owned `*out_caps`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_video_caps(LnvContext *ctx, const LnvGpuDevice *gpu,
                                       const LnvMediaVideoCapsQuery *query,
                                       LnvMediaVideoCaps *out_caps);

/**
 * Enumerate runtime-probed baseline capabilities for all known video codecs (mirrors lnv_media_audio_caps).
 * Pass `out_caps == NULL` or `max == 0` to query total entry count into `*out_count`.
 *
 * @thread owner-thread of `gpu` if `gpu != NULL`; otherwise any-thread
 * @ownership Writes up to `max` entries into caller-owned `out_caps`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_video_caps_list(LnvContext *ctx, const LnvGpuDevice *gpu,
                                            LnvMediaVideoCaps *out_caps, uint32_t max,
                                            uint32_t *out_count);
```

#### 3.3 `LnvMediaSource` 概览信息及视频/字幕轨道枚举

```c
typedef struct LnvMediaSourceInfo {
    uint32_t audio_track_count;
    uint32_t video_track_count;
    uint32_t subtitle_track_count;
    bool     is_seekable;
    bool     tracks_truncated;    /* true when container declared > LNV_MEDIA_MAX_TRACKS (64); extra tracks ignored */
    char     container_name[16];  /* e.g. "mp4", "ivf", "flac", "wav" */
} LnvMediaSourceInfo;

/**
 * Query summary information for `source`, including `tracks_truncated`.
 *
 * @thread any-thread (not concurrent on same instance)
 * @ownership Writes into caller-owned `*out_info`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_BUSY.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_source_info(const LnvMediaSource *source, LnvMediaSourceInfo *out_info);

typedef struct LnvMediaVideoTrackInfo {
    uint32_t             track_index;
    LnvMediaTrackKind    kind;               /* LNV_MEDIA_TRACK_VIDEO */
    LnvMediaCodec        codec;
    LnvMediaBackendLayer backend_layer;      /* resolved decoder layer; NONE if no decoder available */
    uint32_t             width;              /* coded visible width */
    uint32_t             height;             /* coded visible height */
    uint32_t             display_width;      /* SAR-adjusted display width */
    uint32_t             display_height;     /* SAR-adjusted display height */
    uint32_t             bit_depth;          /* 8 or 10 */
    LnvYuvPixelLayout    native_layout;      /* expected decoded layout (may refine after first frame) */
    LnvYuvColorSpace     color_space;
    uint32_t             fps_num;            /* 0 if variable/unknown */
    uint32_t             fps_den;            /* 1 if fps_num == 0 */
    int64_t              duration_ns;        /* 0 if unknown */
    uint64_t             frame_count;        /* 0 if unknown */
    uint32_t             bitrate_bps;        /* 0 if unknown */
    bool                 is_seekable;
    char                 container_name[16]; /* e.g. "mp4", "ivf" */
    char                 language[16];       /* BCP-47 / ISO-639 if present, else "" */
} LnvMediaVideoTrackInfo;

typedef struct LnvMediaSubtitleTrackRef {
    uint32_t          track_index;
    LnvMediaTrackKind kind;         /* LNV_MEDIA_TRACK_SUBTITLE */
    LnvMediaCodec     codec;        /* LNV_MEDIA_CODEC_SRT / WEBVTT / UNKNOWN */
    bool              is_default;
    char              language[16];
    char              title[64];
} LnvMediaSubtitleTrackRef;

LNV_API uint32_t  lnv_media_source_video_track_count(const LnvMediaSource *source);
LNV_API LnvResult lnv_media_source_video_track_info(const LnvMediaSource *source, uint32_t track_index,
                                                    LnvMediaVideoTrackInfo *out_info);
LNV_API uint32_t  lnv_media_source_subtitle_track_count(const LnvMediaSource *source);
LNV_API LnvResult lnv_media_source_subtitle_track_info(const LnvMediaSource *source, uint32_t track_index,
                                                       LnvMediaSubtitleTrackRef *out_info);
```

#### 3.4 拉取式视频解码器（`LnvMediaVideoDecoder`）与解码帧（`LnvMediaVideoFrame`）

```c
typedef uint32_t LnvMediaHwFallbackReason;
#define LNV_MEDIA_HW_FALLBACK_NONE                  0u /* hardware decode active (or SW was requested) */
#define LNV_MEDIA_HW_FALLBACK_NO_GPU                1u /* caller passed gpu == NULL */
#define LNV_MEDIA_HW_FALLBACK_UNSUPPORTED_CODEC     2u /* codec/profile/bit-depth/resolution unsupported in HW */
#define LNV_MEDIA_HW_FALLBACK_API_MISMATCH          3u /* e.g. Windows MF x Vulkan RHI (ADR-0008 OQ-2, TD-022) */
#define LNV_MEDIA_HW_FALLBACK_DRIVER_ERROR          4u /* runtime HW init/decode failed; fell back to SW */
#define LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD 5u /* embedded D3D11 host device lacks ID3D10Multithread protection (§1.4) */

typedef struct LnvMediaVideoDecoderDesc {
    uint32_t      size;                  /* = sizeof(LnvMediaVideoDecoderDesc) */
    uint32_t      track_index;           /* default 0 */
    LnvGpuDevice *gpu;                   /* optional borrowed GPU device for same-API zero-copy; NULL = CPU-only */
    bool          prefer_hardware;       /* default true (use LnvMediaVideoDecoderDesc default helper) */
    bool          allow_software_fallback;/* default true; if false and HW unavailable, create returns UNSUPPORTED */
    uint32_t      max_dav1d_threads;     /* 0 = default min(4, cpu_cores); clamped to [1, 4] (ADR-0008 §7) */
} LnvMediaVideoDecoderDesc;

LNV_INLINE LnvMediaVideoDecoderDesc lnv_media_video_decoder_desc_default(void)
{
    LnvMediaVideoDecoderDesc d;
    d.size = (uint32_t)sizeof(LnvMediaVideoDecoderDesc);
    d.track_index = 0u;
    d.gpu = NULL;
    d.prefer_hardware = true;
    d.allow_software_fallback = true;
    d.max_dav1d_threads = 0u;
    return d;
}

typedef struct LnvMediaVideoDecodeInfo {
    LnvMediaBackendLayer    active_layer;
    bool                    hardware_active;
    bool                    zero_copy_active;
    LnvMediaHwFallbackReason fallback_reason;
    char                    detail[64];
} LnvMediaVideoDecodeInfo;

typedef struct LnvMediaVideoFrameInfo {
    int64_t           pts_ns;          /* presentation timestamp (>= 0) */
    int64_t           duration_ns;     /* frame duration in ns (0 if unknown) */
    uint32_t          width;           /* visible pixels */
    uint32_t          height;
    uint32_t          display_width;
    uint32_t          display_height;
    LnvYuvPixelLayout layout;
    LnvYuvColorSpace  color_space;
    bool              is_keyframe;
    bool              is_gpu_backed;   /* true if frame holds native zero-copy GPU surface */
    uint64_t          gpu_generation;  /* lnv_gpu_device_generation at decode time (0 if CPU-backed) */
} LnvMediaVideoFrameInfo;

typedef struct LnvMediaVideoCpuPlanes {
    const uint8_t *data[3];     /* read-only pointers valid while frame is retained */
    uint32_t       row_pitch[3];/* bytes per row */
    uint32_t       width[3];    /* plane pixel width */
    uint32_t       height[3];   /* plane pixel height */
    uint32_t       plane_count;
} LnvMediaVideoCpuPlanes;

LNV_API LnvResult lnv_media_video_decoder_create(LnvMediaSource *source,
                                                 const LnvMediaVideoDecoderDesc *desc,
                                                 LnvMediaVideoDecoder **out_decoder);
LNV_API void      lnv_media_video_decoder_destroy(LnvMediaVideoDecoder *decoder);
LNV_API LnvResult lnv_media_video_decoder_info(const LnvMediaVideoDecoder *decoder,
                                               LnvMediaVideoDecodeInfo *out_info);

/**
 * Decode the next video frame in presentation order.
 * Returns LNV_OK with `*out_frame == NULL` at clean EOF.
 *
 * @thread owner-thread of `gpu` if created with `gpu != NULL`; otherwise any-thread (non-concurrent)
 * @ownership Caller owns returned `*out_frame` (refcount = 1); release with lnv_media_video_frame_release.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_IO, LNV_ERR_INVALID_DATA,
 *         LNV_ERR_DEVICE_LOST, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_video_decoder_read_frame(LnvMediaVideoDecoder *decoder,
                                                     LnvMediaVideoFrame **out_frame);

/**
 * Seek video decoder to `target_ns` (FAST = nearest keyframe; EXACT = decode & discard up to target_ns).
 * Writes landed PTS to `*out_actual_ns` if non-NULL.
 */
LNV_API LnvResult lnv_media_video_decoder_seek(LnvMediaVideoDecoder *decoder, int64_t target_ns,
                                               LnvMediaSeekMode mode, int64_t *out_actual_ns);

LNV_API void      lnv_media_video_frame_retain(LnvMediaVideoFrame *frame);
LNV_API void      lnv_media_video_frame_release(LnvMediaVideoFrame *frame);
LNV_API LnvResult lnv_media_video_frame_info(const LnvMediaVideoFrame *frame,
                                             LnvMediaVideoFrameInfo *out_info);

/**
 * Map CPU planes of a CPU-backed frame (returns LNV_ERR_UNSUPPORTED on GPU-only zero-copy frames;
 * no implicit GPU->CPU readback stall).
 */
LNV_API LnvResult lnv_media_video_frame_cpu_planes(const LnvMediaVideoFrame *frame,
                                                   LnvMediaVideoCpuPlanes *out_planes);
```

- **无隐式 GPU→CPU 回读**：`lnv_media_video_frame_cpu_planes` 对硬解零拷贝帧直接返回 `LNV_ERR_UNSUPPORTED`，杜绝主线程无意触发昂贵的显存回读停顿；需要 CPU 像素的离线测试/缩略图任务在创建解码器时传 `gpu = NULL`。

---

### 四、SRT / WebVTT 字幕解析接口（`include/lunivect/media.h`，严守 `ADR-0017` OQ-2）

`Lunivect::Media` 仅负责**不可信文本解析、UTF-8 清理、白名单行内样式提取与按时间戳二分查询**；绝不调用 `Text` 或 `UI`。

```c
typedef uint32_t LnvMediaSubtitleFormat;
#define LNV_MEDIA_SUBTITLE_AUTO   0u /* sniff "WEBVTT" header vs SRT numeric cue */
#define LNV_MEDIA_SUBTITLE_SRT    1u
#define LNV_MEDIA_SUBTITLE_WEBVTT 2u

typedef uint32_t LnvMediaSubtitleStyleFlags;
#define LNV_MEDIA_SUB_STYLE_BOLD      (1u << 0) /* <b> */
#define LNV_MEDIA_SUB_STYLE_ITALIC    (1u << 1) /* <i> */
#define LNV_MEDIA_SUB_STYLE_UNDERLINE (1u << 2) /* <u> */
#define LNV_MEDIA_SUB_STYLE_COLOR     (1u << 3) /* <font color="#RRGGBB"> / WebVTT basic color */

typedef uint32_t LnvMediaSubtitleAlign;
#define LNV_MEDIA_SUB_ALIGN_CENTER 0u
#define LNV_MEDIA_SUB_ALIGN_START  1u
#define LNV_MEDIA_SUB_ALIGN_END    2u

typedef uint32_t LnvMediaSubtitleTruncFlags;
#define LNV_MEDIA_SUB_TRUNC_CUE_BYTES   (1u << 0) /* cue text exceeded 4 KiB */
#define LNV_MEDIA_SUB_TRUNC_CUE_COUNT   (1u << 1) /* total cues exceeded 65,536 */
#define LNV_MEDIA_SUB_TRUNC_SPAN_COUNT  (1u << 2) /* style spans in one cue exceeded 64 */
#define LNV_MEDIA_SUB_TRUNC_TAG_DEPTH   (1u << 3) /* tag nesting exceeded 16 */

typedef struct LnvMediaSubtitleSpan {
    uint32_t                   byte_offset; /* valid UTF-8 byte offset within cue->utf8 */
    uint32_t                   byte_len;
    LnvMediaSubtitleStyleFlags flags;
    LnvColor8                  color;       /* valid when LNV_MEDIA_SUB_STYLE_COLOR is set */
} LnvMediaSubtitleSpan;

typedef struct LnvMediaSubtitleCue {
    int64_t                     start_ns;     /* inclusive [start_ns, end_ns) */
    int64_t                     end_ns;       /* strictly > start_ns */
    const char                 *utf8;         /* valid NUL-terminated UTF-8 (normalized \n, U+FFFD on bad bytes) */
    uint32_t                    utf8_size;
    const LnvMediaSubtitleSpan *spans;        /* sorted, non-overlapping or nested-flattened byte spans */
    uint32_t                    span_count;
    LnvMediaSubtitleAlign       align;
    float                       line_percent; /* < 0.0f = default bottom placement; [0.0, 100.0] from WebVTT line: */
} LnvMediaSubtitleCue;

typedef struct LnvMediaSubtitleTrackInfo {
    LnvMediaSubtitleFormat     format;
    uint32_t                   cue_count;
    int64_t                    duration_ns;     /* max(end_ns) across cues, or 0 */
    bool                       truncated;
    LnvMediaSubtitleTruncFlags truncated_flags;
} LnvMediaSubtitleTrackInfo;

LNV_API LnvResult lnv_media_subtitle_open_memory(LnvContext *ctx, const void *data, size_t size,
                                                 LnvMediaSubtitleFormat format,
                                                 LnvMediaSubtitleTrack **out_track);
LNV_API LnvResult lnv_media_subtitle_open_fs(LnvContext *ctx, LnvFileSystem *fs, const char *path,
                                             LnvMediaSubtitleFormat format,
                                             LnvMediaSubtitleTrack **out_track);
LNV_API void      lnv_media_subtitle_destroy(LnvMediaSubtitleTrack *track);

LNV_API LnvResult lnv_media_subtitle_info(const LnvMediaSubtitleTrack *track,
                                          LnvMediaSubtitleTrackInfo *out_info);
LNV_API LnvResult lnv_media_subtitle_cue_at(const LnvMediaSubtitleTrack *track, uint32_t index,
                                            LnvMediaSubtitleCue *out_cue);

/**
 * Query all cues active at `content_ns` (`start_ns <= content_ns < end_ns`).
 * Zero heap allocation; O(log N + K) via start-sorted index + prefix max_end_ns.
 * Writes up to `max_cues` into `out_cues` and total active count into `*out_count`.
 *
 * @thread any-thread (concurrent read-safe)
 * @ownership Borrowed pointers inside `out_cues[i]` stay valid until lnv_media_subtitle_destroy.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_subtitle_query(const LnvMediaSubtitleTrack *track, int64_t content_ns,
                                           LnvMediaSubtitleCue *out_cues, uint32_t max_cues,
                                           uint32_t *out_count);
```

- **解析安全与语义细节**：
  - 自动剥离 UTF-8 BOM；`\r\n` 与 `\r` 统一归一化为 `\n`；非法 UTF-8 字节替换为 `U+FFFD`；
  - WebVTT `NOTE` 注释块、`STYLE`/`REGION` 块跳过（受文件 4 MiB 上限约束）；HTML 实体的最小安全子集（`&amp;`、`&lt;`、`&gt;`、`&nbsp;`）解码；
  - 仅识别白名单标签 `<b>`/`<i>`/`<u>`/`<font color="...">`（6 位十六进制 `#RRGGBB` 及 8 个标准 WebVTT 颜色类名 `white/lime/cyan/red/yellow/magenta/blue/black`）；所有未闭合标签在 cue 末尾自动闭合；未知标签（`<script>`、`<img>`、`{\an8}` 等）静默剥离，绝不透传原始尖括号标签。

---

### 五、`LnvMediaPlayer` 同步播放引擎（`include/lunivect/media.h`）

#### 5.1 状态、时钟与事件

```c
/* Extend LnvMediaSeekMode (RFC-0013 defined EXACT=0, FAST=1): */
#define LNV_MEDIA_SEEK_SCRUB 2u /* keyframe-only preview, coalesced & throttled to scrub_throttle_ns (default 50 ms) */

typedef uint32_t LnvMediaPlayerState;
#define LNV_MEDIA_PLAYER_IDLE        0u /* created, no source opened */
#define LNV_MEDIA_PLAYER_READY       1u /* source opened, paused at initial/seeked position */
#define LNV_MEDIA_PLAYER_PLAYING     2u
#define LNV_MEDIA_PLAYER_PAUSED      3u
#define LNV_MEDIA_PLAYER_BUFFERING   4u /* stalled waiting for demux/decode */
#define LNV_MEDIA_PLAYER_ENDED       5u /* reached end of media */
#define LNV_MEDIA_PLAYER_DEVICE_LOST 6u /* paused awaiting lnv_media_player_on_device_restored */
#define LNV_MEDIA_PLAYER_ERROR       7u /* fatal decode/IO error; inspect poll_event */

typedef uint32_t LnvMediaClockSource;
#define LNV_MEDIA_CLOCK_MONOTONIC 0u /* monotonic H-clock scaled by playback_rate (video-only / muted / out-of-range rate) */
#define LNV_MEDIA_CLOCK_AUDIO     1u /* LnvAudioStream content clock (RFC-0012 LnvAudioPosition) */

typedef struct LnvMediaPosition {
    int64_t             content_ns;      /* audible/visible media position at host_time_ns */
    int64_t             host_time_ns;    /* lnv_time_now_ns() when evaluated */
    int64_t             duration_ns;     /* 0 if unknown */
    uint32_t            generation;      /* increments on every completed Seek / track switch / device restore */
    float               playback_rate;   /* effective rate (0.0 when paused/buffering/ended/device_lost) */
    LnvMediaClockSource clock_source;
    int64_t             av_sync_error_ns;/* last presented video PTS - master clock (diagnostics/benchmarks) */
    LnvMediaPlayerState state;
} LnvMediaPosition;

LNV_INLINE int64_t lnv_media_position_at(const LnvMediaPosition *pos, int64_t target_h_ns)
{
    int64_t dt, out;
    if (pos == NULL) return 0;
    if (pos->state != LNV_MEDIA_PLAYER_PLAYING) return pos->content_ns;
    dt = target_h_ns - pos->host_time_ns;
    out = pos->content_ns + (int64_t)((double)dt * (double)pos->playback_rate);
    return out < 0 ? 0 : out;
}

typedef uint32_t LnvMediaPlayerEventType;
#define LNV_MEDIA_EVENT_NONE                  0u
#define LNV_MEDIA_EVENT_STATE_CHANGED         1u
#define LNV_MEDIA_EVENT_FIRST_FRAME_READY     2u
#define LNV_MEDIA_EVENT_BUFFERING_START       3u
#define LNV_MEDIA_EVENT_BUFFERING_END         4u
#define LNV_MEDIA_EVENT_SEEK_COMPLETED        5u
#define LNV_MEDIA_EVENT_ENDED                 6u
#define LNV_MEDIA_EVENT_HW_FALLBACK_TO_SW     7u /* detail + fallback_reason */
#define LNV_MEDIA_EVENT_KEYFRAME_FALLBACK     8u /* rate > 2x decode lag -> keyframe-only (flag in bool) */
#define LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE  9u /* rate outside [0.5, 2.0], or not 1 on a BITPERFECT or LOW_LATENCY output */
#define LNV_MEDIA_EVENT_DEVICE_LOST_PAUSED    10u
#define LNV_MEDIA_EVENT_DEVICE_RESTORED       11u
#define LNV_MEDIA_EVENT_ERROR                 12u

typedef struct LnvMediaPlayerEvent {
    LnvMediaPlayerEventType  type;
    LnvMediaPlayerState      state;
    LnvResult                error;
    int64_t                  position_ns;
    uint32_t                 generation;
    LnvMediaHwFallbackReason fallback_reason;
    bool                     active;      /* e.g. KEYFRAME_FALLBACK entered vs exited */
    char                     detail[128];
} LnvMediaPlayerEvent;
```

#### 5.2 创建、播放控制与取帧接口

```c
typedef uint32_t LnvMediaPlayerFlags;
#define LNV_MEDIA_PLAYER_MANUAL            (1u << 0) /* no background threads; caller pumps via step_manual (CI/tests) */
#define LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO (1u << 1) /* force software video decode */
#define LNV_MEDIA_PLAYER_LOOP              (1u << 2) /* seamlessly loop at EOF (increments generation) */

typedef struct LnvMediaPlayerDesc {
    uint32_t            size;                   /* = sizeof(LnvMediaPlayerDesc) */
    LnvGpuDevice       *gpu;                    /* optional borrowed GPU device (NULL = headless/CPU-only) */
    LnvAudioOutput     *audio_output;           /* optional borrowed AudioOutput (NULL = video-only / muted) */
    LnvMediaPlayerFlags flags;
    uint32_t            packet_queue_max_bytes; /* 0 = 64 MiB (03-media.md §3) */
    int64_t             packet_queue_max_ns;    /* 0 = 2 s */
    uint32_t            video_frame_queue_count;/* 0 = 4; clamped [2, 16] */
    int64_t             scrub_throttle_ns;      /* 0 = 50 ms (03-media.md §4) */
    uint32_t            memory_budget_bytes;    /* 0 = 128 MiB (03-media.md §8) */
} LnvMediaPlayerDesc;

typedef struct LnvMediaPresentedFrame {
    bool                has_frame;      /* false before first frame or after clear/device_lost */
    bool                changed;        /* false when same video PTS is reused across display vblanks */
    bool                zero_copy;      /* true when frame arrived via ADR-0008 same-API zero-copy */
    uint64_t            frame_serial;   /* monotonically increments on each new presented frame */
    int64_t             pts_ns;
    int64_t             duration_ns;
    uint32_t            generation;     /* matches LnvMediaPosition::generation */
    uint32_t       display_width;  /* SAR-adjusted display size */
    uint32_t       display_height;
    LnvGpuYuvFrame yuv;            /* borrowed LnvGpuTexture handles valid until next acquire/lost/destroy */
} LnvMediaPresentedFrame;

LNV_API LnvResult lnv_media_player_create(LnvContext *ctx, const LnvMediaPlayerDesc *desc,
                                          LnvMediaPlayer **out_player);
LNV_API void      lnv_media_player_destroy(LnvMediaPlayer *player);

/* Source & track management (source & subtitle track are borrowed until close/clear/destroy;
 * fails with BUSY if source is already attached to another decoder/player) */
LNV_API LnvResult lnv_media_player_open(LnvMediaPlayer *player, LnvMediaSource *source);
LNV_API void      lnv_media_player_close(LnvMediaPlayer *player);
LNV_API LnvResult lnv_media_player_select_video_track(LnvMediaPlayer *player, uint32_t track_index);    /* UINT32_MAX = disable */
LNV_API LnvResult lnv_media_player_select_audio_track(LnvMediaPlayer *player, uint32_t track_index);    /* UINT32_MAX = disable */
LNV_API LnvResult lnv_media_player_set_subtitle_track(LnvMediaPlayer *player,
                                                      const LnvMediaSubtitleTrack *track);              /* NULL = clear */

/* Transport & rate control (zero blocking IO on owner-thread) */
LNV_API LnvResult lnv_media_player_play(LnvMediaPlayer *player);
LNV_API LnvResult lnv_media_player_pause(LnvMediaPlayer *player);
LNV_API LnvResult lnv_media_player_stop(LnvMediaPlayer *player);
LNV_API LnvResult lnv_media_player_seek(LnvMediaPlayer *player, int64_t target_ns, LnvMediaSeekMode mode);
LNV_API LnvResult lnv_media_player_set_rate(LnvMediaPlayer *player, float rate);   /* [0.25f, 4.0f] */
LNV_API LnvResult lnv_media_player_set_volume(LnvMediaPlayer *player, float gain); /* linear >= 0.0f */
LNV_API LnvResult lnv_media_player_set_muted(LnvMediaPlayer *player, bool muted);

/* Clock, events & presentation (non-blocking, steady-state zero heap allocation) */
LNV_API LnvResult lnv_media_player_position(const LnvMediaPlayer *player, LnvMediaPosition *out_pos);
LNV_API bool      lnv_media_player_poll_event(LnvMediaPlayer *player, LnvMediaPlayerEvent *out_event);

/**
 * Select and prepare the video frame for predicted display presentation time `t_present_ns`
 * (H-clock nanoseconds; 0 = lnv_time_now_ns()).
 * Performs GPU presentation-ring management (reusing slots with last_used_frame <= completed_frame)
 * and same-API zero-copy or CPU upload strictly on the GPU owner thread.
 * When called repeatedly between video frame timestamps (e.g. 240 Hz display / 30 fps video),
 * returns `changed = false` with zero upload/copy and zero heap allocation.
 * Must be called inside an open GPU frame (between lnv_gpu_begin_frame and lnv_gpu_end_frame)
 * when `gpu != NULL` and a new frame needs upload/copy.
 *
 * @thread owner-thread
 * @ownership `out_frame->yuv.planes` are borrowed until next acquire_frame, on_device_lost, close, or destroy.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
 *         LNV_ERR_DEVICE_LOST, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_media_player_acquire_frame(LnvMediaPlayer *player, int64_t t_present_ns,
                                                 LnvMediaPresentedFrame *out_frame);

/**
 * Query active subtitle cues at `t_present_ns` (evaluated against master content clock).
 * Zero heap allocation.
 */
LNV_API LnvResult lnv_media_player_active_subtitles(const LnvMediaPlayer *player, int64_t t_present_ns,
                                                    LnvMediaSubtitleCue *out_cues, uint32_t max_cues,
                                                    uint32_t *out_count);

/* GPU device-lost recovery & memory pressure (03-media.md §8-§9, PoC-9) */
LNV_API LnvResult lnv_media_player_on_device_lost(LnvMediaPlayer *player);
LNV_API LnvResult lnv_media_player_on_device_restored(LnvMediaPlayer *player);
LNV_API LnvResult lnv_media_player_trim_memory(LnvMediaPlayer *player);

/* Deterministic manual stepping (valid only when LNV_MEDIA_PLAYER_MANUAL is set) */
LNV_API LnvResult lnv_media_player_step_manual(LnvMediaPlayer *player, uint32_t max_video_frames,
                                               uint32_t max_audio_frames);
```

#### 5.3 关键运行时契约（消除二义性）

1. **音画主从同步与速率范围**：
   - 当存在音频轨、`audio_output != NULL`、且 `0.5f <= rate <= 2.0f`（`BITPERFECT` 与 `LOW_LATENCY` 输出则为 `rate == 1.0f`）：音频内容时钟为主时钟；速率 `!= 1.0f` 时在内部 `LnvAudioStream` 上挂载 `LNV_AUDIO_DSP_STRETCH`（`tempo = rate, pitch_semitones = 0.0f`），改回 1 时把解码器放回听到的位置，再取下变速器，它存着的声音因此不会丢（`KI-328`）；源不能定位时，变速器以 `tempo = 1` 留着；
   - 当 `rate < 0.5f || rate > 2.0f`（`BITPERFECT` 与 `LOW_LATENCY` 输出则为 `rate != 1.0f`）或无音频轨时：自动静音音频轨（发出 `LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE`）并切换至单调视频主时钟，**不失败**；
   - 修订（2026-12-23，`T5-OPUS-P`）：原文规定 `BITPERFECT` 输出在任何速率下都静音，由 `RFC-0036` §3.7 取代。1 倍速不需要处理样本，所以正常出声；
   - 修订（2027-01-01，`KI-356`）：`LOW_LATENCY` 输出不支持挂载 `LNV_AUDIO_DSP_STRETCH`，故速率 `!= 1.0f` 时与 `BITPERFECT` 同等待遇：自动静音音频轨、发 `LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE` 并改用单调时钟按设定速率推进；1 倍速下照常出声并保留音量/静音控制；
   - `rate > 2.0f` 且连续 2 帧以上视频解码落后于主时钟时，自动降级为仅解码关键帧并发送 `LNV_MEDIA_EVENT_KEYFRAME_FALLBACK`（`active = true`），速率降回 `<= 2.0f` 或追上后恢复（`active = false`）。
2. **Seek 与 `generation` 契约**：
   - 三种 Seek 均在属主线程**异步投递**（零解码 IO），由后台工作线程（或手动模式下的 `step_manual`）执行；
   - 连续快速调用 `LNV_MEDIA_SEEK_SCRUB` 时，合并旧请求并节流至每 `scrub_throttle_ns`（默认 50 ms）执行一次关键帧解码；随后调用 `EXACT` 或 `FAST` 会立即取消挂起的 `SCRUB` 并执行最终定位；
   - Seek 完成时将音频流 `lnv_audio_stream_seek_reset` 与视频首帧对齐，递增 `generation`（`+1`），并发送 `LNV_MEDIA_EVENT_SEEK_COMPLETED`。该事件只回应 `lnv_media_player_seek()`，合并的请求只回应一次；`stop()`、重播、循环、换轨和速率恢复时播放器自己的定位不发；
   - 目标限制在 `[0, duration]`；从投递起 `position()` 就报告目标，声音到位后时钟才继续走；`ERROR` 状态返回 `LNV_ERR_PRECONDITION`；`ENDED` 状态下 seek 后变为 `PAUSED`。
3. **GPU 设备丢失恢复严格顺序（`07-memory` §4、`PoC-9`）**：
   - 收到 `LNV_EVENT_GPU_DEVICE_LOST`（或 `acquire_frame` 返回 `LNV_ERR_DEVICE_LOST`）后，应用必须在调用 `lnv_gpu_device_recover` / `restore_*` **之前**调用 `lnv_media_player_on_device_lost(player)`；
   - `on_device_lost` 同步暂停后台解码、保存 `resume_pts_ns` 与原来的状态、销毁播放器持有的全部 `LnvGpuTexture`（含导入的零拷贝平面纹理）与平台解码器 GPU 上下文，并置状态为 `LNV_MEDIA_PLAYER_DEVICE_LOST`；
   - GPU 设备恢复后调用 `lnv_media_player_on_device_restored(player)`，播放器重建与新设备绑定的解码器与 GPU 呈现环，对 `resume_pts_ns` 发起 `LNV_MEDIA_SEEK_EXACT`，并回到原来的状态：正在播放的继续播放，已经 `ENDED` 的仍是 `ENDED`，其余为 `PAUSED`。
4. **GPU 呈现环防竞态（零撕裂、零覆写）**：
   - 播放器在 GPU 属主线程维护 `frames_in_flight + 1` 槽位的呈现环；每次向槽位执行 `CopySubresourceRegion` / `lnv_gpu_texture_update` / `CVMetalTextureCache` 导入前，仅选用 `last_used_frame <= lnv_gpu_completed_frame(gpu)` 的空闲槽（`RFC-0009`），并用 `lnv_gpu_current_frame(gpu)` 标记本次使用帧号。稳态播放期间呈现环纹理复用，**零堆分配、零每帧新建纹理**。
5. **播放结束、循环与停止**：
   - `ENDED` 的条件是所选轨道全部放完：最后一个样本已离开扬声器（计入设备延迟），最后一帧已显示完它的时长（没有取走的画面到时间就丢掉，不影响结束；应用隔多久查一次，`ENDED` 最多就晚多久）。容器声明的时长可能缺失或有误，只在没有任何解码器时作数。`position()`、`poll_event()`、`acquire_frame()` 都会推进这个判断，只放声音的应用不需要调用 `acquire_frame()`；文件带视频轨而应用不取帧时，应以 `UINT32_MAX` 关掉视频轨，省下解码；
   - `LOOP`：没有视频轨时，解码器回到 0 后接着写同一个音频流，两轮之间没有间隙；有视频轨时，放完后定位到 0。每轮 `generation` 加 1，`position()` 属于正在听到的那一轮。不能定位的源放一遍后 `ENDED`；
   - 不能定位的源 `stop()` 后停在 `READY`、位置 0；此时或 `ENDED` 后调用 `play()` 返回 `LNV_ERR_UNSUPPORTED`，应用需要重新打开它；
   - 速率超出 `[0.5, 2]` 期间音频流暂停，解码跟着时钟走并丢弃输出；速率恢复后声音从当前位置接上；
   - 换轨从当前位置继续，不调用读取器的 `cancel`，会等正在进行的一次读取；只有 `close()`、`destroy()` 调用它。不能定位的源只能放打开时选的轨道：可以关掉，不能换（`LNV_ERR_UNSUPPORTED`）；
   - `pause()` 后设备还会放完已经交给它的声音（蓝牙可达几百毫秒），`position()` 跟着走到最后听到的位置再停，恢复时不跳；
   - 输出因设备断开自己暂停了流（`LNV_AUDIO_ON_DISCONNECT_PAUSE`）时，`play()` 让声音继续；
   - 每个错误只报告一次，之后停止解码；`stop()` 可以离开 `ERROR`。

---

### 六、`VideoView` 控件元数据与纯 UI 喂帧接口（`metadata/widgets/VideoView.json`、`include/lunivect/ui.h`）

#### 6.1 元数据定义（`metadata/widgets/VideoView.json`）

- 基类：`Control`；`content`: `"none"`；`category`: `"display"`；`semantics`: `{ "role": "image" }`（与 Windows UIA `Image` 映射兼容，无需新增 UIA ControlType）；默认 `clip = true`。
- 控件属性（经 `tools/metagen/metagen.py` 生成至 `ui_widgets.h`、`widget_tables.c`、`schemas/`、`docs/widgets/`，向 `metadata/ids.json` 只追加分配）：

| 属性名 | 类型 | 默认值 | `affects` | 说明 |
|---|---|---|---|---|
| `fit` | `Enum`（`contain`, `cover`, `fill`, `none`, `scaleDown`） | `"contain"` | `["measure", "render"]` | 视频在控件内容区内的缩放方式（与 `Image.fit` 一致；`fit=none` 时 1 个视频像素按 1 DIP 居中绘制） |
| `tint` | `Color` | `#FFFFFFFF` | `["render"]` | 乘算色调（支持动画，用于淡入/压暗背景视频） |
| `sampling` | `Enum`（`linear`, `nearest`） | `"linear"` | `["render"]` | 纹理过滤模式 |
| `showSubtitles` | `Bool` | `true` | `["render"]` | 是否绘制叠加字幕 |
| `subtitleFontSize` | `Float`（`8..96`） | `20.0` | `["render"]` | 字幕字号（DIP） |
| `subtitleColor` | `Color` | `#FFFFFFFF` | `["render"]` | 默认字幕前景色（可被 cue 行内颜色覆盖） |
| `subtitleBackground` | `Color` | `#000000B3` | `["render"]` | 字幕底板圆角胶囊背景色（alpha=0 时不画） |
| `subtitleMarginBottom` | `Float`（`0..256`） | `24.0` | `["render"]` | 默认底边距（DIP） |

- 继承自 `Control` 的 `cornerRadius`、`background`、`borderBrush`、`borderThickness`、`padding`、`opacity` 自动生效：绘制视频帧与字幕前按内容区圆角自动压入 `lnv_canvas_push_clip_rounded_rect`。
- 控件组归属见 **OQ-1**（推荐归入 `LNV_WIDGETS_EXTENDED` 并提供 `lnv_ui_register_widget_video_view`）。

#### 6.2 纯 UI 喂帧与字幕接口（`include/lunivect/ui.h`，零 Media 依赖）

```c
typedef struct LnvVideoSubtitleSpan {
    uint32_t  byte_offset;
    uint32_t  byte_len;
    uint32_t  style_flags; /* bit0=bold, bit1=italic, bit2=underline, bit3=has_color */
    LnvColor8 color;
} LnvVideoSubtitleSpan;

typedef struct LnvVideoSubtitleCue {
    const char                 *utf8;
    uint32_t                    utf8_size;
    const LnvVideoSubtitleSpan *spans;
    uint32_t                    span_count;
    uint32_t                    align;        /* 0=center, 1=start, 2=end */
    float                       line_percent; /* < 0 = default bottom */
} LnvVideoSubtitleCue;

/**
 * Bind the current Render2D YUV frame to a VideoView node (zero dependency on Lunivect::Media).
 * Pass `frame == NULL` to clear the video surface.
 * Only invalidates render (lnv_node_invalidate_render) unless `display_width`/`display_height` changed.
 * Safe against stale GPU handles: during draw, VideoView checks texture validity via lnv_gpu_texture_desc
 * and draws background only if stale, never poisoning LnvCanvas sticky error state.
 *
 * @thread ui-thread
 * @ownership Copies descriptor struct; borrows `frame->planes` until next set_frame or clear.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a VideoView), LNV_ERR_STALE_HANDLE, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_video_view_set_frame(LnvUi *ui, LnvNode node,
                                           const LnvGpuYuvFrame *frame,
                                           uint32_t display_width, uint32_t display_height);

/**
 * Update the active subtitle cues displayed over a VideoView node (copied into node cache).
 * Pass `cue_count == 0` (or `cues == NULL`) to clear subtitles.
 * If cues are byte-identical to the currently cached cues, returns LNV_OK with ZERO heap allocation
 * and ZERO text re-shaping.
 *
 * @thread ui-thread
 * @ownership Copies UTF-8 text and style spans into the node's subtitle layout cache.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_LIMIT_EXCEEDED (> 8 simultaneous cues or > 4 KiB per cue), or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_video_view_set_subtitle(LnvUi *ui, LnvNode node,
                                              const LnvVideoSubtitleCue *cues, uint32_t cue_count);
```

#### 6.3 可选零依赖边内联桥接（`include/lunivect/media_ui.h`，见 OQ-3）

- 当调用方同时启用 `Lunivect::Media` 与 `Lunivect::UI` 时，可包含 `include/lunivect/media_ui.h`（纯头文件 `LNV_INLINE`，不新增库目标、不新增 `modules.json` 边）：
  - `LNV_INLINE LnvResult lnv_media_player_sync_video_view(LnvMediaPlayer *player, LnvUi *ui, LnvNode video_view, int64_t t_present_ns)`：在栈上最多取 8 条活跃字幕与当帧 `LnvMediaPresentedFrame`，仅在 `frame.changed` 或字幕时间区间变化时调用 `lnv_video_view_set_frame` / `lnv_video_view_set_subtitle`，稳态零堆分配。

---

### 七、兼容性、零链接与可测试性

1. **向后兼容（`RFC-0013`）**：
   - `LnvMediaCodec` / `LnvMediaBackendLayer` / `LnvMediaSeekMode` 均在原值之后追加，不改变任何 Phase 3 已有枚举值与结构体布局；
   - `LNV_ENABLE_AUDIO=OFF` 时，`LnvMediaPlayer` 仍可编译运行纯视频/单调时钟播放（`audio_output` 必为 `NULL`）。
2. **`LNV_ENABLE_MEDIA=OFF` 零链接验证**：
   - `tools/checks/check_media_zero_link.py` 在 Windows / Linux / macOS 三个桌面 `OFF` 任务中同时断言无 `dav1d`、`mfplat`/`mfreadwrite`、`VideoToolbox`/`AVFoundation`、`libavcodec`/`libavformat` 符号，并在 `ON` 构建上运行 `--expect-present` 反证。
3. **测试与 Fuzz 计划（对应 `T4-MED-02/03/04`）**：
   - **T4-MED-02**：Windows MF + D3D11 零拷贝与软解回退；**D3D11 多线程并发压测**（开启 D3D11 调试层 `LNV_GPU_DEVICE_DEBUG` + ASan，UI 线程渲染循环与 `[media-worker]` MF DXVA 解码并发跑 1,000 帧，断言调试层零跨线程错误/告警与 ASan 零错误；另测未开 `ID3D10Multithread` 的嵌入式宿主 D3D11 设备不被篡改且回退 CPU 上传并上报 `LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD`）；`dav1d 1.5.5` + IVF/MP4（`av01`）跨平台基线；`ADR-0008` 免专利合成测试视频（固定 15 帧关键帧间隔）打开→首帧、1000 次随机 `EXACT` Seek（PTS 误差 ≤ 1 帧）、> 64 轨道容器 `tracks_truncated == true` 且越界选轨返回 `LNV_ERR_NOT_FOUND`、BT.601 vs BT.709 有限/全范围离屏 Golden、模拟 GPU 设备丢失恢复续播、手动确定性模式音画同步与 `0.25×`–`4.0×` 速率测试、稳态播放零堆分配测试、`fuzz_media_video_container` 60 s 冒烟；
   - **T4-MED-03**：SRT/WebVTT 解析正反单测（UTF-8 BOM/非法字节/白名单标签/未闭合标签/恶意嵌套/RTL/CJK/4 MiB 拒绝/65,536 截断）、`VideoView` 5 种 `fit` + 圆角裁剪 + 字幕渲染三后端离屏 Golden、`LNV_ENABLE_MEDIA=OFF` 下合成 YUV 帧驱动 `VideoView` 单测、`fuzz_media_subtitle` 60 s 冒烟；
   - **T4-MED-04**：macOS VideoToolbox + `CVMetalTextureCache`、Linux `dav1d`（及可选动态 FFmpeg 能力探测）、Android `AMediaCodec` + `AHardwareBuffer` 交叉编译与 `shared.exports`、三桌面零链接守卫全绿。

---

## 审定决议（2026-12-10，Claude）

1. **OQ-1（`VideoView` 控件组归属）**：采纳 **方案 A**。归入现有 `LNV_WIDGETS_EXTENDED`，同时保留单独注册函数 `lnv_ui_register_widget_video_view`，不新增组掩码。
2. **OQ-2（`LnvMediaVideoFrame` 与 `LnvMediaSubtitleTrack` 对象形式）**：采纳 **方案 A**。视频帧用不透明指针 + 原子引用计数（`retain`/`release`），字幕轨用不可变快照 + `destroy`，句柄标签段 `0x68–0x6F` 继续保留。
3. **OQ-3（`LnvMediaPlayer` → `VideoView` 桥接形态）**：采纳 **方案 A**。`include/lunivect/media_ui.h` 仅放纯头文件 `LNV_INLINE` 同步助手，不新增库目标、不新增 `modules.json` 模块依赖边。
4. **OQ-4（Render2D YUV→RGB 绘制原语）**：采纳 **方案 A**。在 `render2d.h` 内置一等绘制原语 `lnv_canvas_draw_yuv`，原生支持 2 平面 `NV12`/`P010` 与 3 平面 `I420`/`I420_10LE`/`I422`/`I444`，`Render2D` 零依赖 `Media`。
5. **Windows D3D11 多线程保护（§1.4，仅针对 D3D11）**：Lunivect 自建 D3D11 设备在 `create`/`recover` 时始终启用 `ID3D10Multithread::SetMultithreadProtected(TRUE)`（保持 `gpu.h` 后端无关，未竞争开销 ~2–4 µs/帧可忽略）；嵌入式宿主 D3D11 设备若未启用则绝不代开，自动回退 CPU 上传并上报 `LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD`；`[media-worker]` 仅做解码不做 RHI 调用，`CopySubresourceRegion` 仅在 `[owner-thread]` 执行；`T4-MED-02` 增加开 D3D11 调试层 + ASan 的 1,000 帧并发渲染/解码压测。
6. **轨道上限截断语义（§3.1、§3.3）**：容器总轨道数 > 64 时确定性仅记录前 64 条、忽略其余并在 `LnvMediaSourceInfo::tracks_truncated` 报告 `true`；越界查询/选轨返回 `LNV_ERR_NOT_FOUND`。

---

## 修订记录

- **2027-01-01（Claude 审定 / Neon 实现，`KI-356`）**：§5.3 第 1 条补充 `LOW_LATENCY` 输出不支持变速器，速率 `!= 1.0f` 时与 `BITPERFECT` 同样静音并切换单调时钟、发送 `LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE`。
- **2026-12-23（Claude，`T5-OPUS-A`）**：§5.3 第 2 条补充 `SEEK_COMPLETED` 的范围、目标上限和定位期间的位置；新增第 5 条，写明播放结束、循环、停止、静音速率、换轨和错误的行为。公共函数与结构体不变。
- **2026-12-10（Claude / Neon，PR #161 & `T4-MED-04`）**：明确 §3.1 视频尺寸总像素上限为 8K UHD（`8192 × 4320 = 35,389,440`，横竖屏统一由解封装器与解码器拒绝）；明确 §6.1 `VideoView.fit` 影响 `measure` 与绘制区域计算，且 `fit=none` 按 1 视频像素 = 1 DIP 显示。
