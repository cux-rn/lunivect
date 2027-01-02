# 11 · 跨平台策略

> 状态：Phase 0 草案 · 2026-12-01
> 原则：Windows 首发，但**第二个桌面平台在 Phase 1 就参与**；不等 Windows 完成再移植。

## 1. 平台分级

| 等级 | 含义 | 平台（Phase 1 → 1.0） |
|---|---|---|
| Tier 1 | 每次提交构建 + 全量测试，阻断合并与发布 | Windows x64（D3D11、Vulkan）· Linux x64（Vulkan；Wayland 与 X11 经 SDL3） |
| Tier 2 | 每次提交构建 + 冒烟测试；问题登记为已知问题即可发布 | macOS arm64（Metal，Phase 2 起）· Android arm64-v8a（Vulkan，Phase 2 PoC 起）· Windows ARM64 |
| Tier 3 | 仅构建或社区维护 | Linux arm64、macOS x64、iOS arm64（Phase 7 升级） |
| 远期 | 未承诺 | WASM/WebGPU、嵌入式 Linux（DRM/KMS） |

1.0 发布要求：Windows x64、Linux x64、macOS arm64 均为 Tier 1。

**最低系统版本**：

| 系统 | 最低版本 | 写在哪里 |
|---|---|---|
| Windows | 10 1809（`01-product-positioning.md` §5） | — |
| macOS | **12.0**（2027-01-02 定） | 预设里的 `CMAKE_OSX_DEPLOYMENT_TARGET`；没有写目标版本的人由 `CMakeLists.txt` 给 12.0，写了别的（包括环境变量 `MACOSX_DEPLOYMENT_TARGET`）照别人的 |
| Android | 8.0（API 26） | 预设、`docs/guides/10-android-app.md` |
| iOS | 15.0 | 预设、`docs/guides/09-ios-app.md` |

macOS 上用到更新的接口时要写 `@available`，编译时 `-Wunguarded-availability-new` 会查，警告当错误。**没有在 macOS 26 以外的版本上运行过**：GitHub 的机器只有新系统。

## 2. 为什么第二平台选 Linux 而不是 macOS

- Vulkan 后端可以在同一台 Windows 开发机上先行开发与调试，再在 Linux 验证——成本最低。
- Linux CI 资源便宜，且有 lavapipe（Mesa 的 CPU Vulkan 实现）用于无 GPU 的渲染测试。
- macOS 需要 Apple 硬件进行交互测试。⚠ **需要负责人确认团队是否有可用的 Mac**；没有的话 Metal 后端只能依赖 CI，风险升高（见风险登记 RK-09）。

## 3. 每个平台的技术栈

| 平台 | 图形 | 平台层 | 音频（miniaudio 后端） | 媒体（默认） | 字体发现 |
|---|---|---|---|---|---|
| Windows | D3D11（主）、Vulkan（可选）、D3D12（待定） | SDL3（→ 可能原生 Win32） | WASAPI（共享/独占） | Media Foundation | DirectWrite 系统字体集合 + 回退 |
| Linux | Vulkan | SDL3（Wayland / X11） | PipeWire/PulseAudio/ALSA（miniaudio 支持范围以其文档为准） | FFmpeg（可选）/ GStreamer（评估） | fontconfig |
| macOS | Metal | SDL3 | Core Audio | AVFoundation / VideoToolbox | Core Text |
| Android | Vulkan（1.1 基线，待 PoC 核验覆盖率） | 自研 GameActivity 后端 | AAudio（OpenSL ES 兜底） | MediaCodec（NDK `AMediaCodec`） | 系统字体配置 / `AFontMatcher`（API 29+） |
| iOS | Metal | 自研（UIKit 宿主） | AVAudioSession + Core Audio | AVFoundation | Core Text |

Linux 媒体后端无"系统统一媒体框架"，是跨平台策略中最不确定的一项：默认可选 FFmpeg（用户提供/发行版提供），并评估 GStreamer（LGPL）。在 PoC-9 中定。

## 4. 软件渲染兜底（CI 与无 GPU 环境）

不自研 CPU 光栅化器。使用系统/社区提供的软件实现：

| API | 软件实现 | 用途 |
|---|---|---|
| D3D11/D3D12 | WARP（Windows 内置） | Windows CI、远程桌面、虚拟机 |
| Vulkan | lavapipe（Mesa） | Linux CI；Windows 本机测试用 mesa-dist-win 的 lavapipe（`VK_ADD_DRIVER_FILES`），Windows CI 把它注册到 `HKLM\SOFTWARE\Khronos\Vulkan\Drivers` 后使用（提权进程忽略驱动环境变量） |
| Metal | 无软件实现 | macOS CI 必须在可访问 GPU 的 runner 上运行（GitHub 托管 macOS runner 的 GPU/Metal 可用性**待核实**） |

## 5. 平台差异的处理原则

1. 差异封装在后端；公共 API 行为一致，由一致性测试约束。
2. 无法一致的地方**显式暴露**而不是悄悄降级：例如能力查询 `lnv_gpu_device_caps()`、`lnv_platform_caps()`。
3. 平台特色能力通过平台扩展头文件提供（见平台文档 §6）。
4. 文件路径、换行符、大小写敏感性：内部统一 UTF-8 + `/`；`res://` 路径**大小写敏感**（在 Windows 上也检查大小写匹配，防止"Windows 上能跑、Linux 上找不到文件"）。

## 6. 渲染一致性测试（Golden Image）

- `tests/golden/`：每个测试场景渲染到离屏纹理，回读后与参考图比较。
- 比较方法：逐像素差 + 允许阈值（抗锯齿边缘因光栅化规则不同允许 ±2/255，像素数比例 ≤ 0.1%）；文本场景另做"字形位置"结构比较。
- 参考图按后端存储（`d3d11/`、`vulkan/`、`metal/`），后端之间差异超过阈值视为缺陷而不是更新参考图。
- 更新参考图需要人工确认并在 PR 中附差异图。

**实现（T1-GPU-05，2026-12-02）**：`tests/golden/`。
- 场景：清屏、三角形边缘、最近邻采样、线性采样加着色、半透明混合、视口与裁剪、渲染到纹理再采样。最后一个场景同时断言方向，防止上下颠倒。
- 渲染：128×128 离屏渲染，回读后按上面的规则比较。失败时把实际图和差异图（超出的像素标红）写到 `<build>/golden-out/<backend>/`，CI 上传为产物。
- 参考图：存放在 `tests/golden/ref/<backend>/`，由软件光栅化器渲染，与 CI 一致：D3D11 用 WARP，Vulkan 用 lavapipe（2026-12-03 起）。两组参考图在 7 个场景中最大只差 1/255。用 `python tools/golden/update.py <build>` 或 `LNV_GOLDEN_UPDATE=1` 重新生成。`LNV_GOLDEN_HARDWARE=1` 改用硬件渲染，结果与参考图比较。
- 格式：参考图用测试代码自带的无压缩 PNG 读写，不引入图片库。图片解码库的选型属于 T1-IMG-01。

## 7. 时间表（与路线图对应）

| 阶段 | Windows | Linux | macOS | Android | iOS |
|---|---|---|---|---|---|
| Phase 1 | D3D11 + Vulkan，Tier 1 | Vulkan，Tier 1 | — | 无头 ELF 构建 + Vulkan 离屏冒烟 | — |
| Phase 2 | — | — | Metal 后端，Tier 2 | GameActivity 窗口 PoC | — |
| Phase 1–3 | Win32 原生后端（仅当 PoC-3 需要，见 ADR-0004） | — | — | — | — |
| Phase 3–4 | — | — | Tier 1 候选 | Tier 2 | — |
| Phase 7 | ARM64 Tier 1 | arm64 Tier 2 | x64 Tier 3 | 输入法/生命周期完整 | Tier 2 |

## 8. Windows ARM64（`T7-WIN-01`，2027-01-02）

**只在 GitHub 的 Windows 11 ARM64 虚拟机（`windows-11-arm`，Cobalt 100，4 个核）上跑过，没有在真机上试过。** 负责人没有这种电脑。

源码和 x64 是同一份，没有单独的分支。编译器两种：MSVC、clang-cl，警告当错误。图形只有软件渲染（WARP）：D3D11、D3D12 的用例在上面跑；
Vulkan 编进去了，那台机器没有驱动，**没有跑过**。测试用的参考图和 x64 是同一套。

和 x64 不同、所以专门查过的：

| 查什么 | 查的结果 |
|---|---|
| 内存次序。x64 的写不换次序，ARM 会，x64 上看不出错 | 逐处读了 `src/` 里用原子变量传数据的地方：音频的队列、时钟、播放状态、混音参数的回收，任务、日志、诊断、界面和窗口的跨线程唤醒。错了一处：音频的历史环（KI-2304），已修。`order.`（`tests/unit/test_order.c`）和 `audio.concurrency.` 在 ARM 上连跑 300 遍都对；故意去掉屏障会被抓到 |
| 浮点数转整数，值放不下时：x64 得到 `0x80000000`，ARM 得到最接近的 | 3898 项用例在 ARM 的 Mac 上带着 `-fsanitize=float-cast-overflow` 跑过，一处也没有。以后由 `linux-clang-asan` 预设一直查 |
| `char` 有没有符号 | Windows ARM64 上和 x64 一样有符号；安卓上没有符号，一直在跑 |
| 读没有对齐的地址 | 解析文件的地方都用 `memcpy` 或逐字节读；同一次检查带着 `alignment`，`src/` 里一处也没有 |
| 自旋等待 | 都有 `lnv_cpu_relax`（ARM 上是 `yield`）或让出线程 |
| D3D 映射的内存 | 上传的内容写完以后才交给 `ExecuteCommandLists`，回读在栅栏完成以后才映射，由接口保证看得见 |

向量指令给了多少：[`performance/03-vector-instructions.md`](../performance/03-vector-instructions.md)。体积：[`performance/01-budget.md`](../performance/01-budget.md) §7。

本机没有 ARM64 的编译库也能查语法（几秒到几分钟，不链接）：`python tools/checks/arm64_syntax.py --build <x64 的构建目录> --changed`。
