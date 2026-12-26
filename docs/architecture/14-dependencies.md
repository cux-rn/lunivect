# 14 · 第三方依赖与许可证矩阵

> 状态：Phase 0 草案 · 核验日期 2026-12-01
> 版本号来自 GitHub Releases API 或官方下载页；许可证来自仓库许可证原文。**体积为数量级估计，未实测**，PoC-5 实测后替换。
> 本文不是法律意见；正式发布前需完成许可证审计（ADR-0009 前置条件）。

## 1. 总表

| 依赖 | 核验版本（日期） | 许可证（SPDX） | 用途 / 模块 | 必须？ | 平台 | 再分发义务 | 静态链接 | 体积量级 | 主要安全风险 | 替代方案 | 未来自研？ |
|---|---|---|---|---|---|---|---|---|---|---|---|
| **SDL3** | 3.4.22（2026-12-01），2026-12-03 入库：`third_party/SDL3`，只含 CMake 构建、头文件、源码与 Wayland 协议（约 33 MB），静态库，只开视频与对话框子系统（`third_party/CMakeLists.txt`）。内含 HIDAPI（按其 BSD 许可使用）、yuv2rgb（BSD-3-Clause）、Khronos EGL/GLES 头文件（Apache-2.0/MIT）、wayland-protocols（MIT） | Zlib | 桌面平台后端 | 否（Embedded 不需要） | Win/mac/Linux | 无强制署名（不得冒称原作） | ✓ | ~1 MB（精简） | 输入/窗口处理缺陷 | 原生后端 | 按需替换 Windows 后端 |
| SDL_GPU | 同 SDL3 | Zlib | **不采用**作为 RHI | — | — | — | — | — | — | 自研 RHI | — |
| **FreeType** | 2.15.0（2026-10-12），2026-12-04 **已入库** `third_party/freetype`：头文件与 Text 用到的模块（TrueType、CFF、sfnt、PostScript 辅助、自动提示、抗锯齿光栅化），配置见 `third_party/lnv_ftoption.h`、`lnv_ftmodule.h` | FTL 或 GPL-2.0+（二选一） | 字体解析与光栅化 / Text | 是（Text） | 全部 | **FTL 要求在产品文档中注明使用 FreeType** | ✓ | 实测 443 KiB（x64 Release，T2-DEP-01 的配置） | 恶意字体（历史上有多个 CVE） | stb_truetype（功能不足）、平台光栅化 | 否 |
| **HarfBuzz** | 15.2.0（2026-11-19），2026-12-04 **已入库** `third_party/harfbuzz`：单文件构建 `harfbuzz.cc`，不接 FreeType/ICU/GLib/平台整形 | MIT（"Old MIT"）；USE 表部分来自微软数据（MIT，`src/ms-use/COPYING`） | 文本整形 / Text | 是（复杂文本） | 全部 | 保留版权声明 | ✓（C++，单文件 `harfbuzz.cc`） | 实测 1051 KiB（完整整形，x64 Release）；精简配置的效果由 T2-POC-T1 测 | 恶意字体 | 平台整形（DirectWrite/CoreText，行为不一致） | 否 |
| **SheenBidi** | 3.0.0（2026-01-24），2026-12-04 **已入库** `third_party/sheenbidi` | Apache-2.0 | Unicode 双向算法 / Text | 是（RTL） | 全部 | 保留许可证（上游没有 NOTICE 文件） | ✓（C） | 实测 95 KiB（x64 Release） | 低 | FriBidi（LGPL，静态链接不便）、ICU | 否 |
| **libunibreak** | 8.0.1（2026-11-16），2026-12-04 **已入库** `third_party/libunibreak`（Unicode 17.0 数据） | Zlib | 断行、断词、字素簇 / Text | 是 | 全部 | 同 Zlib | ✓（C） | 实测 128 KiB（x64 Release） | 低 | ICU（体积大） | 否 |
| ICU | 79.1（2026-10-22） | Unicode-3.0 | **默认不采用**；Android 可用系统 ICU NDK 接口 | 否 | — | 保留声明 | ✓ | 数据 20 MB+ | — | 上两项 | — |
| utf8proc | 2.12.0（2026-09-25） | MIT | Unicode 规范化（NFC/NFD）、大小写折叠 / Text（可选） | 否 | 全部 | 保留声明 | ✓ | ~0.3 MB | 低 | 自研表 | 否 |
| stb_image | v2.34（主干 6b5799ba，无发布标签） | MIT 或 Public Domain | 图片解码 / Image（候选，**未选**，ADR-0011） | — | — | — | ✓ | 实测 +70–88 KB（PNG+JPEG，x64） | **历史上有越界类问题**；JPEG 与 libjpeg-turbo 不逐像素一致 | Wuffs | 否 |
| **Wuffs** | v0.4.0-alpha.12（提交 7f70dda9；0.4 仍是 alpha） | 单文件 C 版本为 Apache-2.0 **或** MIT，**按 MIT 使用**（入库时核对，ADR-0011） | 图片解码 / Image（T1-IMG-01） | 是 | 全部 | 保留 MIT 声明 | ✓ | 实测 +203–253 KB（PNG+JPEG，x64） | 设计上边界检查；与解码代码同一翻译单元、函数全为 static，不导出符号 | stb_image | 否 |
| **miniaudio** | 0.11.26（2026-12-09 **已入库** `third_party/miniaudio`，提交 `877ea4a7c260`；仅低层设备层 `MA_NO_DECODING`，ADR-0013） | Unlicense OR MIT-0（按 MIT-0 使用） | 音频设备后端 / Audio | 是（Audio） | 全部 | 无 | ✓（单文件 C，`MA_API static`） | 实测 +156.5 KiB（x64 Release 仅设备层；与 Stretch/SpeexDSP/KISS 合计测试可执行文件 253.5 KiB） | 低（不含解码器） | 直接用平台 API | 后端层可按平台替换（原生 PipeWire 见 TD-018） |
| **Signalsmith Stretch**（+ **signalsmith-linear**） | 1.4.0 + 0.6.4（2026-12-09 **已入库** `third_party/signalsmith-stretch` 与 `third_party/signalsmith-linear`，提交 `a670068d9aeb` / `de55e6a50ffc`，ADR-0014） | MIT | 独立变速变调 / Audio（`LNV_AUDIO_STRETCH` 可选） | 否 | 全部 | 保留声明 | ✓（C++ 头文件，单内部 TU） | 实测 +69.5 KiB（x64 Release） | 低（入口 `try/catch bad_alloc`） | Rubber Band（GPL，**禁用**）、SoundTouch（LGPL） | 否 |
| **KISS FFT** | 131.2.0（2026-12-09 **已入库** `third_party/kissfft`，提交 `7bce4153c6bc`，ADR-0014 方案 2A） | BSD-3-Clause | 频谱 FFT / Audio | 是（Audio） | 全部 | 保留声明 | ✓（4 个纯 C 文件） | 实测 +8.0 KiB（x64 Release） | 低 | PFFFT（备选，TD-020） | 否 |
| **SpeexDSP**（仅重采样器 7 文件） | 1.2.1（2026-12-09 **已入库** `third_party/speexdsp`，标签 `SpeexDSP-1.2.1` 提交 `1b28a0f61bc3`，7 文件与官方 `speexdsp-1.2.1.tar.gz` 逐字节一致，ADR-0016） | BSD-3-Clause | 高质量重采样器（默认 Q8）/ Audio | 是（Audio） | 全部 | 保留声明 | ✓（单 TU `EXPORT static`，经 `os_support.h` 挂接 `LnvAllocator`） | 实测 +11.0 KiB（x64 Release SSE2） | 低 | 自研 Kaiser 多相 sinc | 否 |
| **dr_libs**（`dr_wav`/`dr_flac`/`dr_mp3`） | 提交 `dfbebc36e7a1`（2026-11-26；2026-12-09 **已入库** `third_party/dr_libs`，ADR-0013 / ADR-0015） | Unlicense OR MIT-0（按 MIT-0 使用） | Layer 1 WAV/RF64、FLAC、MP3 解码 / Media | 是（Media） | 全部 | 无 | ✓（单头文件 C，`DR*_API static`） | 实测 ~+196 KiB（x64 Release；与 Ogg/Opus/Vorbis 合计测试可执行文件 680.5 KiB） | 不可信媒体输入（外层硬上限 + libFuzzer） | 平台框架 / FFmpeg | 否 |
| **libogg** / **libopus** / **libvorbis** | `ogg` v1.3.6（`be05b13e98b0`）、`opus` v1.6.1（`22244de5a79b`）、`vorbis` 1.3.7+`2026-08-04` UAF 修复（`1b75110b5a27`）；2026-12-09 **已入库** `third_party/{ogg,opus,vorbis}`（ADR-0014 / ADR-0015） | BSD-3-Clause（Opus 含免版税专利许可） | Layer 2 Ogg Opus / Vorbis 解码 / Media（`LNV_MEDIA_CODEC_OPUS`/`VORBIS` 可选） | 否 | 全部 | 保留声明 | ✓（静态库，隐藏可见性，零导出符号） | 实测静态库：`lnv_ogg` 48.8 KiB、`lnv_vorbis`（仅解码）449.4 KiB、`lnv_opus` 1,126.1 KiB（`.lib` 原始归档；链接后含 `dr_libs` 总可执行文件 680.5 KiB，x64 Release） | 不可信容器与码流输入（`ENABLE_HARDENING` + 外层硬上限 + libFuzzer） | 平台框架 / 动态 FFmpeg | 否 |
| PFFFT | 1.3.2（2026-11-29，marton78/pffft） | BSD 类，源自 FFTPACK 的 UCAR 许可（`LicenseRef-PFFFT`） | FFT / Audio（**未选**，留待 TD-020 实时卷积评估） | 否 | 全部 | 保留声明 | ✓ | 实测 +20.5 KiB | 低 | KISS FFT（已采纳） | 可能 |
| **FFmpeg** | 9.1 "Gauss"（2026-11-20） | LGPL-2.1+（禁用 `--enable-gpl/--enable-nonfree` 时） | 可选媒体后端 / Media | 否 | 全部 | **动态链接、提供对应源码、声明 LGPL、EULA 不得禁止逆向等**（官方清单） | 不建议 | 数 MB–数十 MB | **大量解析器攻击面**；需及时更新 | 平台媒体框架（默认） | 否 |
| dav1d | 1.5.5（2026-11-16，GitHub 只读镜像的最新标签；镜像注明源站为 code.videolan.org，镜像 2026-12-02 仍在更新）。本机网络连不上 VideoLAN，未在源站核对 | BSD-2-Clause（镜像 COPYING） | AV1 软件解码（可选） | 否 | 全部 | 保留声明 | ✓ | ~1–2 MB | 输入解析 | 平台/FFmpeg | 否 |
| **volk** | **已入库** `third_party/volk`：标签 `vulkan-sdk-1.4.363.0`（与 Vulkan-Headers 同版本） | MIT | Vulkan 函数加载 / GPU | 是（Vulkan） | Vulkan 平台 | 保留声明 | ✓ | 极小 | 低 | 自写加载器 | 可能 |
| **Vulkan Memory Allocator** | **已入库** `third_party/vma`：v3.5.0（2026-10-26） | MIT | Vulkan 显存分配 / GPU | 是（Vulkan） | Vulkan 平台 | 保留声明 | ✓（C++） | ~0.2 MB | 低 | 自研子分配器 | 否 |
| **Vulkan-Headers** | **已入库** `third_party/vulkan-headers`：标签 `vulkan-sdk-1.4.363.0`，只取 C 头文件 | Apache-2.0 OR MIT（按 MIT 使用） | Vulkan API 头文件；volk 与 VMA 需要 / GPU | 是（Vulkan） | Vulkan 平台 | 保留声明 | 头文件 | 1.6 MB 源码，不进二进制 | 低 | Vulkan SDK（构建机需额外安装） | 否 |
| **D3D12 Memory Allocator** | 3.3.1（2026-12-08 发布，2026-12-15 **已入库** `third_party/d3d12ma`，标签 `v3.3.1` 提交 `effc7adce42a12b4fec956826baaff19d7e26b19`，ADR-0019 / `T6-DEP-01`） | MIT（仓库 `LICENSE.txt`） | D3D12 显存分配 / GPU（仅 `LNV_GPU_D3D12=ON`） | 否 | Windows | 保留 MIT 声明 | ✓（C++17，2 文件，静态库 `lnv_d3d12ma`，零 `dllexport`、零 `d3d12.dll` 静态导入，经 `ALLOCATION_CALLBACKS` 挂接 `LnvAllocator`） | 实测 `lnv_d3d12ma.lib` 606.9 KiB；与 `cgltf`+`Core` 合计 `lnv_deps_3d_tests.exe` 131.0 KiB（x64 Release） | 低 | 纯 `CreateCommittedResource` / 自研 | 否 |
| MoltenVK | 1.4.2（2026-07-24） | Apache-2.0 | **不采用**（macOS 用原生 Metal 后端） | 否 | — | — | — | — | — | Metal 后端 | — |
| **DXC**（工具） | v1.9.2609（2026-09-29）；**已使用**：`tools/shaderc` 的 SPIR-V 输出，版本锁定在 `tools/shaderc/toolchain.json`，发布包核对 sha256 | 发布包附三份许可：LICENSE-LLVM（NCSA）、LICENCE-MIT、LICENSE-MS（微软软件许可条款：仅限在 Windows 上安装使用，限制再分发） | HLSL → SPIR-V（以后 DXIL）；构建期工具，不进运行时 | 构建期 | Windows 工具 | 仓库不收录、不再分发；`fetch_toolchain.py` 只取 `dxc.exe`、`dxcompiler.dll` 与许可文件，不取 `dxil.dll` | — | — | 编译器缺陷 | Slang、glslang | 否 |
| **Slang**（工具，候选） | v2026.23（2026-11-26） | Apache-2.0 WITH LLVM-exception | 着色器语言/多目标编译（候选） | 构建期 | 工具 | 同上 | — | — | — | DXC + SPIRV-Cross | 否 |
| SPIRV-Cross（工具） | `vulkan-sdk-1.4.363.0`（提交 `f11ba9f0`）；**已使用**：`tools/shaderc` 的 MSL 输出。没有二进制发布，克隆标签、核对提交后从源码编译命令行工具 | Apache-2.0 | SPIR-V → MSL | 构建期 | 工具 | 仓库不收录、不再分发 | — | — | 生成代码缺陷 | Slang 直出 | 否 |
| SPIRV-Tools（`spirv-val`，CI） | Ubuntu 24.04 软件源的 `spirv-tools` 包 | Apache-2.0 | 在 Linux CI 上校验入库的 SPIR-V | 仅 CI | Linux CI | 不分发 | — | — | — | DXC 内置校验 | 否 |
| Vulkan 测试环境（仅测试） | Linux CI：Ubuntu 24.04 的 `libvulkan1`、`mesa-vulkan-drivers`（lavapipe）、`vulkan-validationlayers`。Windows：mesa-dist-win 26.3.1 的 lavapipe（`mesa3d-26.3.1-release-msvc.7z`，sha256 核对；本机与 CI 共用）；验证层在本机从源码编译（Vulkan-ValidationLayers `vulkan-sdk-1.4.363.1`，提交 `317cff06`） | 加载器、验证层 Apache-2.0；Mesa MIT | Vulkan 测试与 Golden（T1-GPU-03） | 仅测试 | Linux、Windows | 不分发 | — | — | — | Vulkan SDK（需要管理员安装） | 否 |
| glslang（工具，候选） | 16.6.0（2026-09-11） | 多许可（BSD-3、MIT 等组合） | GLSL/HLSL → SPIR-V | 构建期 | 工具 | — | — | — | — | DXC | 否 |
| FXC / `d3dcompiler_47` | Windows SDK 自带 | 微软 SDK 许可 | HLSL → DXBC（D3D11 必需） | 构建期 | Windows 工具 | 不随应用分发 | — | — | — | 无（D3D11 只接受 DXBC） | 否 |
| **cgltf** | v1.15（2025-02-09 发布，2026-12-15 **已入库** `third_party/cgltf`，标签 `v1.15` 提交 `360db1a95480fe102ae9c69b27c5d101167ff5ba`，单头文件 `cgltf.h` 202,865 B，ADR-0022 / `T6-DEP-01`） | MIT（仓库 `LICENSE`） | glTF 2.0 解析 / 可选扩展 `Lunivect::Ext::ModelImport` | 否（仅 `LNV_ENABLE_MODEL_IMPORT=ON`） | 全部 | 保留 MIT 声明 | ✓（单私有 C TU，隐藏符号零导出，经回调接入 `LnvAllocator`/`LnvFileSystem`） | 实测 `test_3d_deps.c.obj` 211.0 KiB；与 `D3D12MA`+`Core` 合计 `lnv_deps_3d_tests.exe` 131.0 KiB（x64 Release） | 不可信 `.gltf`/`.glb`/URI 输入（外层硬上限 + 沙盒 FS + `cgltf_validate` + `fuzz_gltf`） | `tinygltf` / `fastgltf`（C++ 偏重） | 否 |
| **Lua** | 5.5.1（2026-08-05） | MIT | 可选脚本绑定扩展（**非** Layout） | 否 | 全部 | 保留版权声明 | ✓ | ~0.3 MB | 不可信脚本（沙箱需自行设计） | 无 | 否 |
| SQLite | 3.54.1（2026-10-16，sqlite.org 首页） | Public Domain | Opus 播放器曲库（应用级，非框架） | 否 | 全部 | 无 | ✓ | ~1 MB | 恶意数据库文件 | — | 否 |
| sokol | 主干 | Zlib | **不采用**（仅借鉴设计） | — | — | — | — | — | — | — | — |
| libtess2 | 主干 | SGI Free Software License B 2.0 | 复杂路径三角化（Render2D 候选） | 否 | 全部 | 保留声明（含首次发布日期） | ✓ | 小 | 退化输入 | 自研扫描线/剪耳 | 可能 |
| ThorVG | 主干 | MIT | SVG/Lottie 扩展（候选） | 否 | 全部 | 保留声明 | ✓（C++） | ~1 MB | 恶意 SVG | 自研 SVG 子集 | 否 |
| AccessKit（accesskit-c） | 0.23.2（2026-11-01） | MIT 或 Apache-2.0；含 Chromium 派生 BSD 代码 | 非 Windows 平台无障碍（候选） | 否 | 全部 | 保留声明 | ✓（Rust 编译） | 待测 | 低 | 每平台自研 | 待 ADR |
| GameActivity | `androidx.games:games-activity` 4.4.2（2026-05-06，Jetpack 发布说明） | Apache-2.0（2026-12-03 读过 AOSP `platform/frameworks/opt/gamesdk` 的 LICENSE 与 `GameActivity.h` 文件头） | Android 宿主 / Platform | 是（Android GUI） | Android | NOTICE | 源码编入 | 小 | 低 | NativeActivity | 否 |

## 2. 依赖原则（执行规则）

1. 新增运行时依赖必须提交 ADR，回答本表所有列。
2. **不为小功能引入大依赖**：例如为"读取一个 PNG"引入 ImageMagick 级别的库直接否决。
3. 运行时依赖必须支持静态链接，或者在不可静态链接时（FFmpeg）由可选模块隔离。
4. Copyleft（GPL/AGPL）依赖**禁止**进入运行时；LGPL 依赖只允许以可选、动态链接方式出现。
5. 依赖必须可以随模块裁剪：关闭 Text 后不链接 FreeType/HarfBuzz。
6. 更新策略：安全更新 7 日内评估合入；功能更新随次版本；每次更新附上游变更与 CVE 检查记录。

## 3. 字形与音视频的专利/格式注意事项

- FreeType 的 TrueType 字节码解释器、ClearType 风格子像素渲染相关专利在过去曾受关注；当前 FreeType 默认配置的使用以 FreeType 官方说明为准，发布前法律审查确认。
- H.264/HEVC/AAC 等：见需求审查 R-14。Lunivect 默认不分发这些格式的解码实现。

## 4. 应用分发时的自动合规

- `lnv_third_party_notices()` 返回已链接组件的声明文本（构建时由 `MANIFEST.json` 与启用模块生成）。
- `lunivect pack` 生成 `THIRD_PARTY_NOTICES.txt` 与 SBOM；检测到 LGPL 组件被静态链接时**报错**。
- 模板应用的"关于"对话框默认包含"开源组件声明"入口（满足 FreeType FTL 的文档署名要求）。

## 5. 来源

| 项 | 来源 |
|---|---|
| 版本号 | GitHub Releases API（`/repos/<owner>/<repo>/releases/latest`），2026-12-01 查询 |
| FreeType 版本与许可 | <https://freetype.org/>（2.15.0，2026-10-12）；<https://gitlab.freedesktop.org/freetype/freetype/-/raw/master/LICENSE.TXT> |
| FFmpeg 版本与 LGPL 清单 | <https://ffmpeg.org/download.html>；<https://ffmpeg.org/legal.html> |
| HarfBuzz 许可 | <https://github.com/harfbuzz/harfbuzz/blob/main/COPYING> |
| miniaudio 许可 | <https://github.com/mackron/miniaudio/blob/master/LICENSE> |
| Slang 许可 | <https://github.com/shader-slang/slang/blob/master/LICENSE> |
| DXC 许可 | <https://github.com/microsoft/DirectXShaderCompiler/blob/main/LICENSE.TXT>；发布包内 `LICENSE-LLVM.txt`、`LICENSE-MS.txt`、`LICENCE-MIT.txt`（2026-12-02 读过 v1.9.2609 包内文本） |
| SPIRV-Cross 许可 | <https://github.com/KhronosGroup/SPIRV-Cross/blob/main/LICENSE>（Apache-2.0，2026-12-02 读过 `vulkan-sdk-1.4.363.0` 的 LICENSE） |
| ICU 许可（Unicode License V3） | <https://github.com/unicode-org/icu/blob/main/LICENSE> |
| Lua 许可 | <https://www.lua.org/license.html> |
| SQLite 公有领域 | <https://www.sqlite.org/copyright.html> |
| stb 许可 | <https://github.com/nothings/stb/blob/master/LICENSE> |
| AccessKit 许可 | <https://github.com/AccessKit/accesskit-c>（README License 节） |
| 其余 SPDX | GitHub License API（`/repos/<owner>/<repo>/license`） |
| 2026-12-03 核验（T1-DEP-01） | Wuffs：GitHub 标签与 LICENSE；PFFFT：marton78/pffft 的 LICENSE.txt；SQLite：<https://www.sqlite.org/index.html>；GameActivity：<https://developer.android.com/jetpack/androidx/releases/games> 与 <https://android.googlesource.com/platform/frameworks/opt/gamesdk/>；dav1d：GitHub 只读镜像 videolan/dav1d（源站 code.videolan.org 本机网络不可达，未核对） |
| 已入库依赖 | Vulkan-Headers、volk、VMA：版本、提交、文件范围、哈希与许可见 `third_party/MANIFEST.json`；声明汇总在 `THIRD_PARTY_NOTICES.txt` |
