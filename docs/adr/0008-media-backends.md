# ADR-0008: Media 视频后端分层、软解回退与 Linux 基线、CI 测试视频及跨图形 API 零拷贝矩阵

- 状态：**Accepted（2026-12-10，Claude）**（涉及专利与法律合规边界的对外发布前法律审查仍归负责人确认）
- 日期：2026-12-01（初稿 Claude）；2026-12-10（基于 PoC-9 修订 Neon；2026-12-10 定案 Claude）
- 提出：Claude；修订：Neon
- 关联文档：`docs/tasks/phase4-taskbook.md`（`T4-ADR-01`、`T4-MED-02/03/04`）、`docs/poc/results/poc-9.md`（PR #124）、`docs/adr/0015-media-audio-layers-and-metadata.md`、`docs/multimedia/03-media.md`

---

## 一、背景与 PoC-9 实测事实

`ADR-0008` 初稿确定了“默认使用平台媒体框架（Windows MF、Apple AVFoundation/VideoToolbox、Android MediaCodec），FFmpeg 仅作为可选动态链接后端，关闭 `LNV_ENABLE_MEDIA` 零链接”的大方向。进入 Phase 4 视频实现（`RFC-0019`、`T4-MED-02/03/04`）前，必须依据 `PoC-9`（`docs/poc/results/poc-9.md`）的实测事实，定案以下四个架构问题：
1. **各平台软解回退与 Linux 无 FFmpeg 基线**；
2. **全 CI runner（Windows Server / Linux / macOS / Android）不安装额外软件、不碰专利素材的测试视频方案**；
3. **“解码 API × RHI 后端”跨图形 API 零拷贝矩阵**（为 `RFC-0019` 限定 `gpu.h` / `render2d.h` 的增补范围）；
4. **专利边界、动态 FFmpeg 合规与 `LNV_ENABLE_MEDIA=OFF` 零链接守卫**。

### PoC-9 确立的关键平台事实（`docs/poc/results/poc-9.md`，CI run `48448355719`）

1. **Windows Server CI runner 的 MF 编解码器覆盖有限**：
   - 本机 Windows 11 上 `HEVC`、`VP9`、`AV1` 依赖系统/Microsoft Store 扩展包；
   - GitHub `windows-latest`（Windows Server）实测**仅内置 H.264 / MJPEG / WMV3 / MP4V 的软解码 MFT**（及 H.264 / WMV3 软编码 MFT），**完全没有 HEVC / VP9 / AV1 的 MF 解码器**（`sw=0, hw=0`）；
   - 因此跨三桌面（Windows / Linux / macOS）统一的免专利 CI 测试视频**不能**指望 Windows Server 的 MF 原生支持 VP9/AV1。
2. **不能用 `MFT_ENUM_FLAG_HARDWARE` 判定 Windows DXVA 硬解能力**：
   - Windows 内置 `Microsoft H264 Video Decoder MFT` 及各商店扩展均注册在 `SYNCMFT/ASYNCMFT/LOCALMFT` 下（`hw=0`），在 `IMFSourceReader` 挂载 `MF_SOURCE_READER_D3D_MANAGER` 后才于内部开启 D3D11 DXVA 硬解。Windows 能力查询必须结合 `ID3D11VideoDevice::GetVideoDecoderProfile` + MFT 存在性判定。
3. **MF 解码池纹理缺少 `D3D11_BIND_SHADER_RESOURCE`，必须经单切片中转纹理**：
   - RTX 4070 实测 `IMFDXGIBuffer` 输出 `ArraySize = 9, BindFlags = 0x600`（`DECODER | VIDEO_ENCODER`）；WARP 实测 `ArraySize = 1, BindFlags = 0x400`（`VIDEO_ENCODER`），**均不含 `D3D11_BIND_SHADER_RESOURCE (0x08)`**，不能直接创建 SRV；
   - 通过 GPU 显存内 `ID3D11DeviceContext::CopySubresourceRegion` 拷贝到一张复用的 1 切片 `DXGI_FORMAT_NV12`（`D3D11_BIND_SHADER_RESOURCE`）中转纹理，再以 `R8_UNORM` + `R8G8_UNORM` 双 SRV 供给 BT.709 着色器，**全程零 CPU 拷贝**且避免长占解码器 DPB 池：RTX 4070 打开→首帧 P50 **5.05 ms**、单帧 P50 **0.13 ms**；Windows Server WARP 打开→首帧 **18.86 ms**、单帧 P50 **0.38 ms**、最大色差 **1/255**。
   - **跨图形 API 共享（如 Windows MF D3D11 × Vulkan）也必须作用在这张 1 切片中转纹理上，而不能作用于解码池纹理数组。**
4. **Windows 设备丢失恢复必须整套重建**：
   - D3D11On12 `ID3D12Device5::RemoveDevice()` 触发真实 `DXGI_ERROR_DEVICE_REMOVED`（`0x887A0005`）后，完整释放并重建 D3D11 设备 + `IMFDXGIDeviceManager` + `IMFSourceReader` + `SetCurrentPosition(last_pts)` 即可确定性恢复（本机 48.63 ms、Windows Server CI 113.92 ms，恢复后像素校验通过）。

---

## 二、问题 1：各平台软解回退与 Linux 基线（候选对比）

### 2.1 平台软解现状

| 平台 | 平台框架（默认） | 系统自带软解回退 | 缺口 |
|---|---|---|---|
| Windows | Media Foundation（`IMFSourceReader` + `IMFDXGIDeviceManager`） | 禁用 D3D Manager 后，对已安装 MFT 的编码（必有 H.264/MJPEG/WMV3/MP4V；Win11 桌面常含扩展）自动回退软解 | Windows Server / 精简版 Win10/11 缺 VP9/AV1/HEVC 扩展 |
| macOS | AVFoundation + VideoToolbox（`VTDecompressionSession`） | 系统自带 H.264/HEVC/ProRes/VP9（较新系统）/AV1（M3+ 硬解，软解依赖版本） | 无显著 H.264 缺口 |
| Android | NDK `AMediaExtractor` + `AMediaCodec` | Android CDD 强制要求提供 `c2.android.avc/vp9/av1.decoder` 软件回退 | 机型与 API 级别差异大 |
| Linux | **无统一系统框架** | **无** | 不装可选动态 FFmpeg 时没有任何内置视频解码器 |

### 2.2 候选方案评估

| 方案 | 依赖与许可证 | 上游维护实测（2026-12-10 GitHub API） | 体积与构建开销 | 覆盖能力与优缺点 |
|---|---|---|---|---|
| **方案 A（已采纳）：内置免专利 `dav1d`（AV1 软解）+ 自研受限 IVF/MP4 解封装器** | **`videolan/dav1d`**（**`BSD-2-Clause`** + AOMedia Patent License 1.0，免专利费）；解封装器自研 C17（复用于 Phase 3 已有 MP4 atom 遍历并补齐 IVF 与 MP4 `av01` 采样表，WebM/Matroska 延后并记入 `TD-021`，零额外第三方依赖） | **`1.5.5`**（提交 `6c7bee685677`，最近提交 **2026-12-09**，高度活跃；Chrome/Firefox/VLC/Android 同源） | 源码 `src/` 仅 **38 `.c`（1.6 MiB）+ 42 `.h`** + `src/win32/`；纯 C（`HAVE_ASM=0`）直接由 CMake 编译（CMake 适配置于 `third_party/dav1d/` 外层、不改上游源码），零 Meson/NASM 构建工具依赖；Release 8+10-bit 体积**预估 ~300–550 KiB**（入库 PR 实测四平台增量，超过 **600 KiB** 时重新讨论默认开关；关闭 Media 为 **0 字节**） | ✅ 彻底解决 Linux 无 FFmpeg 基线（开箱即播免专利 8-bit/10-bit AV1）<br>✅ 同步解决 Windows Server / 旧 Win10 缺 AV1 扩展的兜底<br>✅ 全桌面 CI 用同一份免专利 AV1 样本跑通打开/Seek/色彩 Golden<br>✅ `Dav1dPicAllocator` 支持自定义帧池、受控多线程与完整 10-bit（P010/YUV420P10）<br>⚠ 纯 C 模式下 4K60 软解性能弱于汇编版（汇编加速记入 `TD-023`，1080p60/4K60 生产主路径仍靠平台硬解）；入库走独立依赖 PR |
| **方案 B：不内置任何视频软解库（Linux 无 FFmpeg 返回 `UNSUPPORTED`）** | 零新增视频解码依赖（仅保留 `LNV_MEDIA_FFMPEG` 动态加载） | — | +0 KiB | ✅ 体积最小、零新依赖<br>❌ Linux 无 FFmpeg 时视频能力完全不可用，`VideoView` 与播放器视频链路在最小 Linux 环境无法开箱验证<br>❌ 无法提供跨 Windows/Linux/macOS 三平台统一的免专利视频 CI Golden（Windows Server 缺 VP9/AV1、Linux 缺系统框架） |
| **方案 C：内置 `libvpx`（VP9 软解）+ `nestegg`（WebM）** | `webmproject/libvpx`（`BSD-3-Clause`）+ `mozilla/nestegg`（`ISC`） | `libvpx v1.17.0`（2026-12-07）；`nestegg`（2026-09-16） | `libvpx` 仓库 77 MB，构筑系统依赖 Perl/autoconf 生成大量配置头文件，CMake 集成维护成本高；编译体积大于 `dav1d` | ❌ 构建复杂度与体积均劣于 `dav1d`，且 AV1 压缩率与 10-bit 生态面向未来更优 |
| **方案 D：Linux 接入 GStreamer 动态后端** | LGPL 2.1+（系统动态加载） | 活跃 | 仅胶水代码 | ❌ 依赖庞大 GLib/GObject 主循环与插件生态（`gst-plugins-good/bad/ugly/libav` 碎片化），与 Lunivect 轻量/自包含哲学不符，且 Phase 4 已有 `LNV_MEDIA_FFMPEG` 动态加载路线 |

### 2.3 模块开关、线程边界与体积预算约束（已定案）

- **模块开关与体积门槛**：新增 CMake 开关 **`LNV_MEDIA_CODEC_AV1`**（默认随 `LNV_ENABLE_MEDIA=ON` 开启，可显式设为 `OFF` 裁剪至 +0 KiB；当 `LNV_ENABLE_MEDIA=OFF` 时强制不编译、不链接）。独立入库 PR 必须实测四平台 Release 体积增量；**若超过 600 KiB，须回来重新讨论 `LNV_MEDIA_CODEC_AV1` 的默认值**。
- **独立依赖入库约束**：从 VideoLAN 官方源下载 `dav1d 1.5.5` 源码包并核对官方 SHA-256（4 GB 以下按 `AGENTS.md` §3 第 7 条已预先批准）；CMake 适配脚本放在 `third_party/dav1d/` 外层，**不修改上游源码**；`BSD-2-Clause` 声明与 `AOMedia Patent License 1.0` 全文一并写入 `THIRD_PARTY_NOTICES.txt`，并在 `third_party/MANIFEST.json` 与 `HANDOFF.md` 登记来源与哈希。
- **内部线程与帧延迟上限**：`dav1d` 内部工作线程数 `n_threads` 强制设上限为 **`min(4, 逻辑核数)`**（且至少为 1），仅在解码器创建时一次性建立、**绝不随帧创建或销毁**；`max_frame_delay` 固定为常数 **`1`**（保证 Seek 与首帧延迟确定可控，不累积多帧缓冲滞后）。已在 `docs/architecture/08-threading.md` §1 补记“Media 视频解码器内部线程”。
- **纯 C 起步与容器裁剪**：构建期先采用纯 C（`HAVE_ASM=0`、`CONFIG_8BPC=1`、`CONFIG_16BPC=1`），零 NASM/Meson 工具链依赖（SIMD 汇编记入 `TD-023`）。Phase 4 自研解封装器**仅实现 IVF + MP4（`av01` 采样表）**（WebM/Matroska 延后并记入 `TD-021`，收缩不可信解析攻击面），全部设严格尺寸/深度/条目硬上限并接入 `fuzz_media_video_container` 60 s 冒烟。

### 2.4 解码器选择优先级（分层统一）

视频解码延续 `ADR-0015` 的分层原则，按以下顺序回退（并经能力查询与事件诚实上报实际路径与回退原因）：
1. **Layer 1（平台硬件解码）**：Windows MF + DXVA（`IMFDXGIDeviceManager`）、macOS VideoToolbox 硬件加速、Android `AMediaCodec` 硬件解码；
2. **Layer 2（平台软件回退）**：Windows MF 禁 DXVA 软解、macOS VideoToolbox 软解、Android `c2.android.*` 软解；
3. **Layer 3（内置免专利软件基线，若方案 A 获批）**：`dav1d`（AV1 8/10-bit，跨全平台兜底，含 Linux 无 FFmpeg 基线与 Windows Server 缺扩展兜底）；
4. **Layer 4（可选动态 LGPL FFmpeg，`LNV_MEDIA_FFMPEG=ON`）**：运行时 `dlopen`/`LoadLibrary` 加载应用随附或系统提供的 `libavcodec`/`libavformat`/`libavutil`（严格核对主 ABI 版本号，不静态链接，不随 Lunivect 分发二进制）。

---

## 三、问题 2：全平台 CI 测试视频方案（基于 PoC-9 实测）

基于 `PoC-9` 证实“GitHub Windows Server runner 仅内置 H.264/MJPEG/WMV3/MP4V、无 MF VP9/AV1/HEVC”的事实，CI 测试视频采用**双轨设计**（不依赖 runner 预装任何额外软件、不提交任何来源不明或专利版权素材）：

### 3.1 定案方案（方案 A + `tests/media/fixtures/` 合成免专利 AV1 样本）

- 仓库内 `tests/media/fixtures/` 存放两份**100% 程序合成**的极小免专利 AV1 8-bit 样本（BT.601 与 BT.709 有限范围四色条 + 帧号条，IVF/MP4，合计 ≤ 20 KiB）：
  - **关键帧间隔固定为 15 帧**（GOP = 15），保证 1 000 次随机精确 Seek 测试既覆盖非关键帧回溯解码，又能在 CI 内快速完成；
  - 随样本入库可复现生成脚本（记录编码器名称、精确版本号与全部命令行参数），并在 `tests/media/fixtures/README.md` 登记每份样本的 **SHA-256**。

| CI 平台 | 跨平台统一免专利基线测试 | 平台原生硬解/零拷贝/恢复专项测试 | 外部软件依赖 |
|---|---|---|---|
| **Windows CI**（`windows-latest`，WARP） | 解码仓库内极小免专利 **AV1 8-bit 合成测试流**（BT.601 与 BT.709 有限范围四色条 + 帧号条，IVF/MP4，≤ 15 KiB，附开源复现生成脚本），验证打开→首帧、1000 次精确 Seek（≤ 1 帧）与 BT.601 vs BT.709 离屏 Golden | **测试运行期调用 MF 自带 `IMFSinkWriter` 现场合成 1280×720@60 H.264 MP4**（`PoC-9` 实测 CI 耗时 469 ms，零入库专利文件），验证 MF + D3D11 WARP `IMFDXGIDeviceManager` NV12 单切片零拷贝、软解回退及 D3D11On12 `RemoveDevice` 真实设备丢失恢复 | **无** |
| **Linux CI**（`ubuntu-24.04`，lavapipe） | 同一份免专利 **AV1 8-bit 合成测试流**（经内置 `dav1d` 解码），验证打开→首帧、1000 次精确 Seek（≤ 1 帧）、BT.601 vs BT.709 Vulkan 离屏 Golden，并验证不链接 `libavcodec`；另增一条独立用例在系统存在/不存在 `libavcodec.so` 时验证 `LNV_MEDIA_FFMPEG` 动态加载与优雅返回 `UNSUPPORTED` | —（Linux VA-API 硬件互操作留后续阶段） | **无** |
| **macOS CI**（`macos-latest`，Metal） | 同一份免专利 **AV1 8-bit 合成测试流**（经内置 `dav1d` 解码），验证打开→首帧、1000 次精确 Seek（≤ 1 帧）与 BT.601 vs BT.709 Metal 离屏 Golden | **测试运行期调用系统 `AVAssetWriter` 现场合成短 H.264 片段**（零入库专利文件），验证 AVFoundation + VideoToolbox + `CVMetalTextureCache` NV12 零拷贝路径与软解回退 | **无** |
| **Android CI**（NDK r30 交叉编译） | 交叉编译（含 `dav1d` ARM64 纯 C 与 `AMediaCodec` 后端）+ `shared.exports` 符号校验 | 真机 `AMediaCodec` + `AHardwareBuffer` 硬解/零拷贝标为 `manual` | **无** |

> 关键优点：Windows / Linux / macOS 三大桌面 CI runner 全部对**同一份免专利 AV1 测试视频**执行完全一致的打开→首帧、1000 次精确 Seek、BT.601 vs BT.709 色彩矩阵离屏 Golden 与音画同步断言；同时 Windows 与 macOS 各自用操作系统自带编码器现场合成短片回归原生硬解零拷贝链路，仓库内**零专利编码测试文件**。

### 3.2 若采纳方案 B（不内置 `dav1d`）— 备选

- Windows CI：仅运行 `IMFSinkWriter` 现场合成 H.264 回归 MF + D3D11 零拷贝/软解/设备丢失；
- macOS CI：仅运行 `AVAssetWriter` 现场合成 H.264 回归 VideoToolbox + Metal；
- Linux CI：无 FFmpeg 时断言能力查询报告视频不支持且打开返回 `LNV_ERR_UNSUPPORTED`；视频解码/色彩 Golden 仅在显式配置带系统 LGPL FFmpeg 的 runner 上运行（否则 `not tested`）。
- 缺点：三桌面失去统一的免专利视频 Golden 基线，且 Linux 最小环境无法开箱测试 `LnvMediaPlayer` 与 `VideoView`。

---

## 四、问题 3：“解码 API × RHI 后端”跨图形 API 零拷贝矩阵

`RFC-0019` 对 `include/lunivect/gpu.h` 与 `include/lunivect/render2d.h` 的全部增补，**严格以本矩阵为准**。矩阵之外的任何组合一律回退至 CPU 拷贝上传，绝不为冷门组合引入复杂跨 API 驱动黑魔法。

| 解码 API | RHI 后端 | 传输模式 | 零拷贝机制（作用对象与同步） | 失败/不支持时回退 |
|---|---|---|---|---|
| **Windows MF (DXVA D3D11)** | **D3D11** | **零拷贝（Phase 4 `T4-MED-02` 必做）** | 依据 `PoC-9`：不直接对解码池数组建 SRV；GPU 显存内 `CopySubresourceRegion` 拷贝解码切片至一张复用 1 切片 `DXGI_FORMAT_NV12` / `P010` 中转纹理（`D3D11_BIND_SHADER_RESOURCE`），创建双 SRV（`R8_UNORM`+`R8G8_UNORM` / `R16_UNORM`+`R16G16_UNORM`）送入 Render2D YUV→RGB 着色器 | 禁 DXVA 走 `IMF2DBuffer::Lock2D` → CPU 上传至双平面纹理 |
| **Windows MF (DXVA D3D11)** | **Windows Vulkan** | **CPU 上传（Phase 4 定案；互操作记入 `TD-022`）** | Phase 4 不引入跨 API 互操作复杂度，回退 CPU 上传至平面纹理；后续若实装零拷贝，**必须作用在 1 切片中转 NV12/P010 纹理上（绝不作用于解码池数组）**——启用 `D3D11_RESOURCE_MISC_SHARED_NTHANDLE \| SHARED_KEYEDMUTEX` 并经 `VK_KHR_external_memory_win32` + KeyedMutex 导入 | Phase 4 统一走 CPU 上传（从 1 切片中转纹理或软解读取） |
| **macOS VideoToolbox** | **Metal** | **零拷贝（Phase 4 `T4-MED-04` 必做）** | `CVPixelBuffer`（IOSurface-backed `kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange/FullRange` 或 `420YpCbCr10BiPlanar*`）经 `CVMetalTextureCacheCreateTextureFromImage` 生成平面 0（`R8Unorm`/`R16Unorm`）与平面 1（`RG8Unorm`/`RG16Unorm`）两个 `id<MTLTexture>`，直接绑定 Render2D YUV→RGB 着色器 | 非 IOSurface 或格式不支持 → `CVPixelBufferLockBaseAddress` CPU 上传 |
| **Android `AMediaCodec`** | **Vulkan** | **零拷贝（Phase 4 `T4-MED-04` 必做，API 28+）** | 通过 `AImageReader`（`AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE`）取 `AHardwareBuffer`，检测 `VK_ANDROID_external_memory_android_hardware_buffer` 后导入 Vulkan `VkImage`（配合 `VkSamplerYcbcrConversion` 或外部格式采样） | API 26–27 或驱动缺少扩展 → `AImage` CPU 读取上传 |
| **内置 `dav1d`（AV1 软解）** | **D3D11 / Vulkan / Metal** | **CPU 上传（统一路径）** | 8-bit `I420` / 10-bit `I420P10` 经单次拷贝打包/上传至 GPU 双平面或三平面（`R8`/`R16` Y/U/V）纹理，复用同一套 Render2D YUV→RGB 着色器（含 BT.601/BT.709/BT.2020 与有限/全范围） | — |
| **可选动态 FFmpeg（CPU 解码）** | **D3D11 / Vulkan / Metal** | **CPU 上传（统一路径）** | 同上（FFmpeg 硬件上下文 VA-API / D3D11VA 零拷贝不在 Phase 4 范围） | — |
| **其余任意组合**（含 MF 禁 DXVA、Linux 无硬件互操作、软件渲染器） | 任意 | **CPU 上传（统一路径）** | 统一上传至 GPU 平面纹理，复用 Render2D YUV→RGB 着色器 | — |

### 对 `gpu.h` / `render2d.h` 的最小增补边界（供 `RFC-0019` 遵循）
- **Render2D**：仅需支持“双平面 NV12/P010 与三平面 YUV420P/P10 平面纹理采样 + BT.601/BT.709/BT.2020 有限/全范围 YUV→RGB 片段着色器”，以及从外部分离平面纹理创建/更新供 `VideoView` 绘制的受控帧视图；
- **GPU（RHI）**：仅需支持平面纹理格式（`R8_UNORM`、`RG8_UNORM`、`R16_UNORM`、`RG16_UNORM`）及各后端原生外部平面纹理导入（D3D11 `ID3D11Texture2D` 1 切片 NV12/P010 双 SRV 导入、Metal `CVMetalTextureRef` 双平面导入、Android `AHardwareBuffer` 导入，以及按 OQ-2 决定的可选 Win32 外部内存导入），**绝不把 MF/VideoToolbox/MediaCodec 头文件泄漏进 `gpu.h` 或 `render2d.h`**。

---

## 五、问题 4：专利边界、可选动态 FFmpeg 合规与零链接守卫

1. **专利与分发边界（本 ADR 不构成法律意见）**：
   - Windows MF、macOS AVFoundation/VideoToolbox、Android MediaCodec 均调用操作系统已提供的平台框架，Lunivect 自身不分发任何 H.264/HEVC/AAC 编解码器实现；
   - 若采纳方案 A，内置 `dav1d` 仅解码免专利费的 AV1（`BSD-2-Clause` + AOMedia Patent License 1.0），并可通过 `LNV_MEDIA_CODEC_AV1=OFF` 完全关闭；
   - `LNV_MEDIA_FFMPEG`（默认 `OFF`）仅允许运行时动态加载（`dlopen` / `LoadLibrary`）应用开发者自行提供的 LGPL FFmpeg 共享库，**严禁静态链接**，**严禁在 Lunivect 仓库或发行包中分发 FFmpeg 二进制**；文档明确标注专利与 LGPL 合规责任归属应用发布者，且动态 FFmpeg 与单文件自包含发布不兼容（需求审查 R-10）。
2. **`LNV_ENABLE_MEDIA=OFF` 零链接守卫（延续 `ADR-0015`）**：
   - 三桌面 CI（Windows / Linux / macOS）的 `LNV_ENABLE_MEDIA=OFF` 链接器 map + 导入表检查（`tools/checks/check_media_zero_link.py`）同步覆盖新增视频代码与依赖：断言零 `lnv_dav1d`、`src/media/` 目标文件，零 `mfplat.dll`/`mfreadwrite.dll`/`VideoToolbox`/`AVFoundation`/`libavcodec`/`libavformat` 静态或动态导入符号；
   - 同步在 `LNV_ENABLE_MEDIA=ON` 构建上执行 `--expect-present` 反证检查，确保守卫不会因符号名改动而静默失效。

---

## 六、后果与权衡

- **正面**：
  - 按 `PoC-9` 实测规避了 D3D11 解码池纹理无 SRV 标志的坑，跨 API 与同 API 路径统一围绕 1 切片中转纹理设计；
  - 若采纳方案 A，三大桌面开箱具备统一的免专利 AV1 软解基线与 CI 色彩/Seek Golden，且 Linux 无需 FFmpeg 即可完整运行 `LnvMediaPlayer` 与 `VideoView`；
  - 关闭 `LNV_ENABLE_MEDIA` 保持严格零链接、零体积增长。
- **代价**：
  - 若采纳方案 A，Media 启用时新增一个第三方运行时依赖 `dav1d`（纯 C 预估 +300–550 KiB，需独立入库 PR 与 SHA-256 核验），并需维护自研 IVF/MP4/WebM 视频解封装子集及其 libFuzzer 目标；
  - 纯 C 模式 `dav1d` 高分辨率软解吞吐不如汇编版，4K60 软解性能留待后续按需通过 `TECH_DEBT` 引入 SIMD 汇编。

---

## 七、审定决议（2026-12-10，Claude）

1. **OQ-1（软解回退与 Linux 基线）**：**采纳方案 A（内置 `dav1d 1.5.5`，`BSD-2-Clause`）并收紧四项条件**：
   - Phase 4 自研解封装器仅做 **IVF + MP4（`av01` 采样表）**，WebM/Matroska 延后并记入 `TD-021`；
   - `dav1d` 内部线程数 `n_threads` 上限 `min(4, 核数)`（解码器创建时一次建好、不随帧创建），`max_frame_delay` 固定为 `1`，并同步写入 `docs/architecture/08-threading.md` §1；
   - 单独开依赖入库 PR：从 VideoLAN 官方源下载 `1.5.5` 并核对官方 SHA-256，CMake 适配放 `third_party/dav1d/` 外层不改上游源码，`BSD-2-Clause` 与 `AOMedia Patent License 1.0` 全文写入 `THIRD_PARTY_NOTICES.txt`；
   - `LNV_MEDIA_CODEC_AV1` 默认随 `LNV_ENABLE_MEDIA=ON` 开启；入库 PR 实测四平台 Release 体积增量，若超过 **600 KiB** 须回来重新讨论默认值。
2. **OQ-2（Windows MF D3D11 × Windows Vulkan RHI）**：**采纳方案 A**。Phase 4 只做同 API 零拷贝（MF×D3D11、VideoToolbox×Metal、Android `AMediaCodec`×Vulkan）；Windows 上 MF 配 Vulkan RHI 先走 CPU 上传，未来跨 API 互操作路线（作用在单切片中转纹理 + `VK_KHR_external_memory_win32` + KeyedMutex）记入 `TD-022`。
3. **OQ-3（跨平台 AV1 CI 测试视频存放）**：**采纳方案 A**。100% 程序合成的免专利 AV1 样本放 `tests/media/fixtures/`，附记录编码器名称/版本/全部参数的生成脚本、`tests/media/fixtures/README.md` 登记每份样本 SHA-256，且关键帧间隔固定为 15 帧。
4. **法律声明保留**：§五 保持“本 ADR 不构成法律意见”，对外发布前的法律审查归负责人。

---

## 验证

- 已由 `PoC-9`（`docs/poc/results/poc-9.md`，PR #124）在本机 Windows 11（RTX 4070 + WARP）与 GitHub Windows Server CI runner（run `48448355719`）验证 MF 编解码清单、NV12 单切片零拷贝、软解回退与 D3D11On12 设备丢失恢复；
- 方案 A 若获批，依赖入库 PR 实测 `dav1d 1.5.5` 在四平台 Release 下的真实体积增量与编译时长；
- 最终验收见 `T4-MED-02/03/04`（含三桌面 `LNV_ENABLE_MEDIA=OFF` 零链接守卫与 `fuzz_media_video_container` 60 s 冒烟）；对外发布前仍须经法律审查。**本 ADR 不构成法律意见。**
