# PoC-9 结论：Windows Media Foundation + D3D11 NV12 零拷贝硬解、软解回退与设备丢失恢复

> 任务：`T4-POC-02`（`docs/tasks/phase4-taskbook.md` §3.1、`docs/poc/01-poc-plan.md`）· 日期：2026-12-10 · 执行：Neon
> 源码：`poc/9-media-video/poc9_mf_video.cpp`（实验代码，不被 `src/` 引用或复制）
> 原始数据：`poc/9-media-video/data/local_win11.json`
> 测试视频：测试运行期用 Media Foundation 自带 `IMFSinkWriter` + H.264 编码器现场合成 1280×720@60 fps 120 帧（2.0 s、21 359 字节）BT.709 有限范围（16–235）四色条（红/绿/蓝/白 + 底部帧号移动条）MP4，不提交外部来源不明素材。

---

## 1. 测试环境

- **本机（Windows 11 x64，10.0.26300）**：
  - 硬件适配器：`NVIDIA GeForce RTX 4070 Laptop GPU`（D3D11 11.1）
  - 软件适配器：`Microsoft Basic Render Driver`（D3D11 WARP）
  - 构建：`win-msvc-release`（MSVC 19.44，`/W4 /WX`）
- **GitHub Windows Server CI runner（`windows-latest`，CI run `48448355719` / job `148817834701`，`win-msvc-release`）**：已通过 `.github/workflows/ci.yml` 中 `PoC-9 Windows CI runner MF codec & WARP probe`（`poc9_mf_video.exe --ci-probe`）完成实测，详见 §2 与 §3–§4。

---

## 2. Media Foundation 编解码器清单（本机 Windows 11 vs GitHub Windows Server CI runner）

通过 `MFTEnumEx` 分别枚举软件/本地 MFT（`SYNCMFT|ASYNCMFT|LOCALMFT`）与独立硬件 MFT（`HARDWARE`）：

| 格式 | 本机 Win11 软/硬解码 | 本机 Win11 软/硬编码 | CI Windows Server 软/硬解码 | CI Windows Server 软/硬编码 | 代表解码 MFT 名称 |
|---|---|---|---|---|---|
| H.264 | 1 / 0 | 1 / 1 | **1 / 0** | **1 / 0** | `Microsoft H264 Video Decoder MFT` |
| HEVC | 1 / 0 | 1 / 1 | **0 / 0** | **0 / 0** | 本机：`HEVCVideoExtension`；CI：**缺失** |
| VP9 | 1 / 0 | 1 / 0 | **0 / 0** | **0 / 0** | 本机：`VP9VideoExtensionDecoder`；CI：**缺失** |
| AV1 | 1 / 0 | 0 / 1 | **0 / 0** | **0 / 0** | 本机：`AV1VideoExtension`；CI：**缺失** |
| MJPEG | 1 / 1 | 0 / 0 | **1 / 0** | **0 / 0** | `MJPEG Decoder MFT`（本机另有 NVIDIA 硬件 MFT） |
| WMV3 | 1 / 0 | 1 / 0 | **1 / 0** | **1 / 0** | `WMVideo Decoder MFT` |
| MP4V | 1 / 0 | 0 / 0 | **1 / 0** | **0 / 0** | `Mpeg4s Decoder MFT` |

### 关键发现 1：不要用 `MFT_ENUM_FLAG_HARDWARE` 判定 DXVA 硬解能力，且 Windows Server CI 无 HEVC/VP9/AV1 扩展
- Windows 内置的 `Microsoft H264 Video Decoder MFT` 以及商店扩展 `HEVCVideoExtension` / `VP9VideoExtensionDecoder` / `AV1VideoExtension` 均注册在软件/本地 MFT 分类（`hw_dec = 0`），**在向 `IMFSourceReader` 传入 `MF_SOURCE_READER_D3D_MANAGER` 后内部自动启用 D3D11 DXVA 硬件加速**（本机 RTX 4070 实测返回带 `IMFDXGIBuffer` 的 9 切片 GPU 纹理数组）。
- 因此 `ADR-0008` 与 `RFC-0019` 的能力查询（`lnv_media_decoder_caps`）在 Windows 上应结合 `ID3D11VideoDevice::GetVideoDecoderProfile` + MFT 存在性来区分硬件/软件支持，而不能只看 `MFT_ENUM_FLAG_HARDWARE`。
- **CI runner 实测证实**：GitHub `windows-latest`（Windows Server）仅内置 **H.264 / MJPEG / WMV3 / MP4V** 软解码 MFT（及 H.264 / WMV3 软编码 MFT），**完全没有 HEVC / VP9 / AV1 的 MF 解码器**（缺少 Microsoft Store 扩展包）。这一事实直接约束 `ADR-0008` 的跨平台 CI 测试视频与内置软解基线选型。

---

## 3. NV12 零拷贝解码、双 SRV（R8 + R8G8）BT.709 渲染与软解回退

合成 1280×720@60 fps H.264 BT.709 四色条 MP4（120 帧），每组测 10 次“打开→首帧渲染”延迟、120 帧逐帧解码+渲染耗时、BT.709 有限范围 YUV→RGB 着色器色差（四象限中心对比 `(255,0,0)/(0,255,0)/(0,0,255)/(255,255,255)`）与 20 次随机精确 Seek：

| 场景 | 帧传递路径 | 解码纹理 `ArraySize` / `BindFlags` | 打开→首帧 P50 / P95（ms） | 单帧解码+渲染 P50 / P95（ms） | 颜色最大误差（/255） | 20 次随机 Seek 最大 PTS 误差（ms） | 结果 |
|---|---|---|---:|---:|---:|---:|---|
| `hw_d3d11_mgr`（RTX 4070 + D3D Manager） | `gpu_copy_subresource_zero_cpu` | `9` / `0x600` | **5.05 / 6.02** | **0.13 / 3.18** | 2 | 0.01 | PASS |
| `hw_sw_fallback`（RTX 4070 禁 DXVA 软解） | `cpu_sw_upload` | `0` / `0x0` | 10.27 / 11.39 | 0.38 / 0.65 | 2 | 0.01 | PASS |
| `warp_d3d11_mgr`（本机 WARP + D3D Manager） | `gpu_copy_subresource_zero_cpu` | `1` / `0x400` | 10.32 / 11.06 | 0.21 / 4.88 | 2 | 0.01 | PASS |
| `warp_sw_fallback`（本机 WARP 禁 DXVA 软解） | `cpu_sw_upload` | `0` / `0x0` | 10.27 / 10.61 | 1.01 / 1.33 | 2 | 0.01 | PASS |
| `warp_d3d11_mgr`（CI Windows Server，run `48448355719`） | `gpu_copy_subresource_zero_cpu` | `1` / `0x400` | 18.86 / 18.86 | 0.38 / 25.99 | **1** | 0.01 | PASS |
| `warp_sw_fallback`（CI Windows Server，run `48448355719`） | `cpu_sw_upload` | `0` / `0x0` | 15.69 / 15.69 | 6.39 / 9.11 | **1** | 0.01 | PASS |

### 关键发现 2：MF 解码池纹理缺少 `D3D11_BIND_SHADER_RESOURCE`，须做 GPU 内单切片拷贝
- 在 RTX 4070 上，`IMFDXGIBuffer` 返回的是 **`ArraySize = 9`、`BindFlags = 0x600`（`D3D11_BIND_DECODER | D3D11_BIND_VIDEO_ENCODER`）** 的 DPB 纹理数组；在 WARP 上返回 `ArraySize = 1`、`BindFlags = 0x400`（`D3D11_BIND_VIDEO_ENCODER`）。**两者均不含 `D3D11_BIND_SHADER_RESOURCE`（`0x08`）**，因此不能直接在解码器输出纹理上创建 `R8_UNORM` / `R8G8_UNORM` SRV。
- 正确且零 CPU 拷贝的做法：维护一张复用的单切片 `DXGI_FORMAT_NV12` 纹理（`D3D11_BIND_SHADER_RESOURCE`），每帧用 **`ID3D11DeviceContext::CopySubresourceRegion`** 把解码器输出的 `subresource_index` 在 GPU 显存内拷贝到该复用纹理，再用预先创建的双 SRV（`DXGI_FORMAT_R8_UNORM` 采样 Y、`DXGI_FORMAT_R8G8_UNORM` 采样 UV）经 BT.709 片段着色器转 RGBA。
- 该路径在 RTX 4070 上单帧 P50 仅 **0.13 ms**、打开到首帧 P50 **5.05 ms**（远优于 `03-media.md` §3 的 ≤ 150 ms 目标），且同时规避了长占解码器 DPB 槽位导致的解码管线饥饿。
- 软解回退（禁用 `MF_SOURCE_READER_D3D_MANAGER` 与硬件变换）在 RTX 4070 与 WARP 上均能稳定通过 `IMF2DBuffer::Lock2D` + `UpdateSubresource` 复用到同一套双 SRV 着色器，输出像素与硬件路径色差完全一致（最大误差 2/255，属 H.264 4:2:0 量化精度）。

---

## 4. 真实 GPU 设备丢失与恢复（D3D11On12 `ID3D12Device5::RemoveDevice`）

通过 WARP 上的 D3D11On12 设备挂载 `IMFDXGIDeviceManager` + `IMFSourceReader`，连续解码 15 帧后调用 `ID3D12Device5::RemoveDevice()` 触发真实 `DXGI_ERROR_DEVICE_REMOVED`：

| 指标 | 实测结果 |
|---|---|
| 丢失检测 | `loss_detected = true`，`HRESULT = 0x887A0005`（`DXGI_ERROR_DEVICE_REMOVED`） |
| 重建并精确 Seek 续播 | 释放旧 `IMFSourceReader`/`IMFDXGIDeviceManager`/D3D11/D3D12 → 重建新设备与管理器 → `SetCurrentPosition(last_pts)` → 续播 15 帧成功 |
| 恢复耗时 | 本机 Win11：**48.63 ms**；CI Windows Server（run `48448355719`）：**113.92 ms** |
| 恢复后颜色校验 | 本机 Win11 & CI Windows Server 均 PASS（`post_recovery_color_ok = true`，前后各 15 帧） |

### 关键发现 3：设备丢失必须整套重建 `IMFSourceReader` 与 `IMFDXGIDeviceManager`
- `ID3D11Device` 触发 `DXGI_ERROR_DEVICE_REMOVED`（`0x887A0005`）后，仅调用 `ResetDevice` 无法保证既有 `IMFSourceReader` 内部 DXVA 解码器状态干净；按“释放旧 `IMFSourceReader` → 释放旧管理器 → 用恢复后的新 D3D11 设备建新管理器与新 `IMFSourceReader` → `SetCurrentPosition` 跳回上次 PTS”全链路重建耗时约 49 ms，行为确定、无残留句柄。

---

## 5. 对 `ADR-0008` 与 `RFC-0019` 的直接输入建议

1. **D3D11 零拷贝契约**：`LnvMediaVideoFrame` 在 Windows D3D11 上不要求对解码池纹理直接建 SRV，而是通过 `CopySubresourceRegion` 拷贝到 1 切片 `DXGI_FORMAT_NV12`（`D3D11_BIND_SHADER_RESOURCE`）纹理后，再以 R8/R8G8 双 SRV 供给 Render2D 着色器；跨图形 API（Windows MF D3D11 × Vulkan RHI）若采用 `DXGI_SHARED_RESOURCE` / `VK_KHR_external_memory_win32` 同样可直接作用于这张 1 切片复用纹理（而非解码池数组）。
2. **软解回退**：当设备不支持 DXVA（或解码器/分辨率超硬解能力）时，去掉 `MF_SOURCE_READER_D3D_MANAGER` 走 `IMF2DBuffer` → `UpdateSubresource` 复用同一套 NV12 双 SRV 渲染管线即可无缝回退。
3. **CI 测试视频编码（基于 Windows Server CI 实测）**：
   - Windows Server CI runner 仅内置 H.264 / MJPEG / WMV3 / MP4V，**无 MF 原生 VP9 / AV1 / HEVC**；
   - 因此 `ADR-0008` 可采取双轨策略：① 若在 Media 中内置免专利软件解码器（如 `dav1d`，BSD-2，AV1）作为 Linux 无 FFmpeg 基线与跨平台软解兜底，则免专利 AV1 测试视频（现场生成或小体积免版税合成样本）可在 Windows / Linux / macOS 全 CI runner 统一解码；② Windows CI 另可通过 `IMFSinkWriter` 现场合成 H.264 MP4（CI 实测 469 ms，零外部素材）完整回归 MF + D3D11 NV12 零拷贝、软解回退与 D3D11On12 设备丢失恢复。
