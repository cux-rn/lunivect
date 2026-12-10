# 决策索引

> ADR 正文在 `docs/adr/`。负责人的决定与复核意见记录在本文件，按日期追加。

## ADR 列表

| ADR | 标题 | 状态 | 等待 |
|---|---|---|---|
| [0001](docs/adr/0001-record-decisions.md) | 用 ADR/RFC 记录决策 | Accepted | — |
| [0002](docs/adr/0002-c17-core-c-abi.md) | C17 自有代码 + C ABI | Accepted | —（最低 MSVC 19.44，2026-12-04 补记） |
| [0003](docs/adr/0003-own-rhi-backends.md) | 自研 RHI；D3D11 + Vulkan 首批 | Accepted（2026-12-04） | D3D12 对比在 Phase 6 前 |
| [0004](docs/adr/0004-platform-sdl3-then-native.md) | 平台层：SDL3 起步，按需原生 | Accepted（2026-12-07，PoC-3） | 正式版 Windows 11、微软拼音/搜狗/韩语、DPI 切换的复测（KI-025） |
| [0005](docs/adr/0005-text-stack.md) | 文本栈 | Accepted（2026-12-04；彩色字形 2026-12-07） | PoC-5（体积） |
| [0006](docs/adr/0006-layout-language.md) | Layout 语言与 `.lnvl` 扩展名 | 扩展名 Accepted；语法 Proposed | PoC-L（语法） |
| [0007](docs/adr/0007-context-no-globals.md) | 显式 Context、无全局状态 | Accepted | — |
| [0008](docs/adr/0008-media-backends.md) | 媒体后端 | Proposed | PoC-9、法律审查 |
| [0009](docs/adr/0009-project-license.md) | 项目许可证 MIT | Accepted | 运行时依赖入库时逐项复核（T1-DEP-01） |
| [0010](docs/adr/0010-brand-assets.md) | 品牌资产与派生色 | Accepted | — |
| [0011](docs/adr/0011-image-decoder-wuffs.md) | 图片解码采用 Wuffs | Accepted | — |
| [0012](docs/adr/0012-metal-backend-objc-mrc.md) | Metal 后端采用 Objective-C 与 MRC | Accepted（2026-12-05） | — |
| [0013](docs/adr/0013-audio-backend-and-decoders.md) | Audio 设备后端（miniaudio 低层）与基础解码归属 Media（独立 dr_libs） | Accepted（2026-12-09，Claude） | Media 分层见 ADR-0015；Linux 原生 PipeWire（TD-018） |
| [0014](docs/adr/0014-audio-dsp-and-codecs.md) | Audio DSP（Signalsmith Stretch + KISS FFT）与扩展编解码归属 Media | Accepted（2026-12-09，Claude） | AAC/ALAC 与 Media 分层见 ADR-0015；PFFFT 备选（TD-020） |
| [0015](docs/adr/0015-media-audio-layers-and-metadata.md) | Media 音频四层解码边界、自研元数据解析器、输入硬上限与零链接验证 | Accepted（2026-12-09，Claude） | Layer 4 动态 FFmpeg 留待 Phase 4–5 |
| [0016](docs/adr/0016-audio-resampler.md) | Audio 模块高质量重采样器选型（SpeexDSP 1.2.1，默认 Q8） | Accepted（2026-12-09，Claude） | T3-DEP-01 入库与 T3-AUD-01 跨平台 CI 复测 |

## 负责人决定（来自需求审查）

| 编号 | 问题 | 决定 | 日期 |
|---|---|---|---|
| R-01 | 1.0 范围 | 采纳建议：1.0 = Core…Studio MVP + 基础 Audio，桌面三平台；Media/3D/移动端为 1.x | 2026-12-01 |
| R-04 | "3 MB 基础程序"定义 | 采纳需求审查中的定义 | 2026-12-01 |
| R-09 | 音频播放模式 | 采纳：BitPerfect / Standard / LowLatency / Creative 四种互斥模式 | 2026-12-01 |
| R-17 | 布局扩展名 | `.lnvl` / `.lnvlb` | 2026-12-01 |
| R-18 | 名称 | Neon = 参与开发的 Gemini 模型；播放器名为 Opus（独立开源项目，现基于 Qt6）；代码中 `neon` 仅指 ARM SIMD、`opus` 仅指 Opus 编解码器 | 2026-12-01 |
| ADR-0009 | 许可证 | MIT | 2026-12-01 |
| ADR-0010 | 派生色 | 采纳 Vector Deep / Slate Deep | 2026-12-01 |
| RK-09 | 是否有 Mac 硬件 | 未答复，保持开放 | — |

## 决定记录

- 2026-12-01 · 负责人：需要负责人决定的事项全部采纳架构师推荐；目标重申为"比 Qt6、Dear ImGui 更好的可视化、跨平台、轻量、低依赖、高功能、高性能框架"。
- 2026-12-01 · 负责人：由 Claude 先实现第一版地基（Core 模块与工程基础设施），Neon 在此基础上继续 PoC 与 Phase 1 其余任务。
- 2026-12-01 · 负责人：建立 GitHub 仓库并提交。仓库默认设为 **私有**（名称/商标尚未核验，公开前完成 BRAND.md §9 核验）。
- 2026-12-02 · 负责人："CI 过了就合并 PR，继续往下做"。PR #1 在 CI 10/10 通过后合并，**没有非作者审查**（AGENTS.md §3 的要求由负责人对该 PR 豁免）。后续 PR 是否同样豁免，由负责人逐个决定；复核者仍可事后审查已合并代码，意见按新 PR 处理。
- 2026-12-02 · 负责人：PR #2 按同样方式处理（"照旧，绿了就合并"），CI 11/11 通过后合并。
- 2026-12-02 · 负责人：任务书中分给 Neon 的 T1-GPU-01（RHI 公共层）改由 Claude 实现。
- 2026-12-02 · 负责人：PR #4 CI 全绿后合并；接着由 Claude 实现 T1-GPU-04（着色器工具）与 T1-GPU-05（Golden）。本次只做 DXBC（本机与 CI 都有 fxc）；SPIR-V/MSL 需要下载 DXC 与 SPIRV-Cross，下载前请负责人确认。
- 2026-12-03 · 负责人：PR #7（DEP-01 的 Vulkan 依赖）在 CI 全绿后合并。T1-GPU-03（Vulkan 后端）由 Claude 实现，**一个 PR 做完**（独立模式与嵌入一起）。负责人同意下载三样测试用的东西到 `D:\Tool`：Vulkan-ValidationLayers 源码自行编译、mesa-dist-win 的 lavapipe、LunarG Vulkan SDK。SDK 安装程序的 UAC 提示被取消，所以本机改用源码编译的验证层（结果相同，不需要管理员权限）。
- 2026-12-03 · 负责人：PR #6 在 CI 12/12 通过后合并（macOS 任务第一次没分到 runner，重跑通过）。T1-DEP-01 由 Claude 实现，**这次只入库 Vulkan 这组**（Vulkan-Headers、volk、VMA），同时完成清单、校验脚本、声明生成与矩阵核验；SDL3 与文本栈到 PLAT-01、Text 开工前再入库，届时先请负责人确认下载。
- 2026-12-03 · 负责人：同意增加 macOS CI 任务，用 Metal 编译器检查 shaderc 生成的 MSL（`.github/workflows/shaders-macos.yml`），**只在着色器、`tools/shaderc` 或该工作流本身变化时运行**，以控制私有仓库 macOS 分钟的 10 倍计费。
- 2026-12-02 · 负责人：PR #5 CI 全绿后合并。负责人同意下载 DXC（v1.9.2609 发布包，sha256 核对）与 SPIRV-Cross（源码，`vulkan-sdk-1.4.363.0`），用来实现 shaderc 的 SPIR-V/MSL 输出。两者都只是构建期工具，仓库不收录。
- 2026-12-02 · 负责人：PR #3 CI 全绿后合并；T1-GPU-02（D3D11 后端）也由 Claude 实现，先于 GPU-04（着色器工具）进行。测试用的着色器在测试运行时由系统自带的 `d3dcompiler_47.dll` 编译，库本身仍不在运行时编译 HLSL（RHI §4）。
- 2026-12-03 · 负责人：PR #8（GPU-03）与 #9（状态文档）在 CI 全绿后合并。负责人要求 CI 绿了就自动合并，不必每次提醒。
  - GitHub 自带的自动合并只等“必需检查”，而私有仓库在免费套餐下设置不了必需检查（分支保护与 rulesets 接口返回 403）。
  - 因此加 `merge-on-green` 标签和 `.github/workflows/merge-on-green.yml`：打了标签的 PR 在头提交的全部检查通过后由工作流合并、删除分支，并在 main 上补跑该 PR 跑过的工作流。用工作流令牌合并不会触发 push 工作流，所以要补跑。
  - **标签代表负责人同意合并。** Claude 按负责人“绿了就合并”的长期指示，给自己开的 PR 打标签；其他人的 PR 是否打标签由负责人决定。非作者审查仍按 2026-12-02 的记录由负责人豁免。
- 2026-12-03 · 负责人：PR #10（merge-on-green）在 CI 全绿后手动合并。T1-AND-01（Android 无头构建）由 Claude 实现。
  - 负责人同意下载 NDK r30（Google 官方 `android-ndk-r30-windows.zip`，728 MB，SHA-1 与 Google SDK 仓库清单一致），装到开发机的 Android SDK。
  - 测试设备：真机做验收，MuMu 模拟器作对照（负责人选“两者都用”）。
- 2026-12-03 · Claude（架构）：TD-006 按其中列出的第二种方案偿还：`LNV_BUILD_SHARED` 构建**单个**动态库 `Lunivect::Lunivect`，包含所有已启用模块，只导出 `LNV_API` 函数；模块库始终是静态库。
  - 原因：单个库只需要一个导出宏，不改公共头文件；静态模块库仍供单元测试（要用内部函数）和静态链接的用户使用。
  - 以后若要按模块分发多个动态库，仍需每模块一个导出宏，届时要先写 RFC。
- 2026-12-03 · 负责人：**先把 Phase 1（地基）做完，之后交给其他 AI 开发。**
  - 同意下载：SDL3 源码（3.4.x 最新补丁）、stb_image 与 Wuffs（比较后只入库一个）、resvg（构建期图标工具）、PresentMon（本机测量工具）。每项都核对哈希。
  - Phase 0b PoC：已被正式实现回答的，由 Claude 补记结论并更新 ADR；文本栈、布局语言、彩色 Emoji、音频等后续阶段的 PoC 交接给其他 AI。
- 2026-12-03 · Claude（架构）：RFC-0001（GPU 设备丢失后恢复、D3D11 纹理导入）Accepted，按负责人 2026-12-01 的长期决定采纳；非作者复核待 T0-REVIEW。
- 2026-12-03 · Claude（架构）：RFC-0002（Platform 模块 Phase 1 API、Core 的 `LnvEvent`）Accepted，同上。
  - Platform 用 `lnv_platform_*` 前缀，`lnv_window_*` 留给 App。
  - 后端 SPI 在 Phase 1 不公开。
- 2026-12-03 · Claude（架构）：RFC-0003（App 模块 Phase 1 API）Accepted，同上。同一 RFC 给下层加了两个函数：
  - GPU 的 `lnv_gpu_swapchain_wait`（帧外等交换链名额，使 09 §2 的"先等交换链、后采样输入"成立；后端 SPI 末尾加可选成员）；
  - Platform 的 `lnv_platform_set_live_resize_callback`（Windows 模态尺寸调整循环里渲染）。
  - Phase 1 的 App 直接使用 GPU：modules.json 中 app → ui → render2d → gpu 的传递依赖已允许，不新增依赖边。
- 2026-12-03 · Claude（架构）：ADR-0011（图片解码用 Wuffs，按 MIT 使用；stb_image 不入库）与 RFC-0004（Image 模块 API）Accepted，同上。依据是实测比较：JPEG 只有 Wuffs 与参考解码器逐像素一致，Wuffs 的边界安全由语言保证；代价是体积多约 130–170 KB（x64）。
- 2026-12-04 · 负责人：基准报告的环境快照保留前 20 个 CPU 占用进程的名称（02-benchmark-spec §1 的要求），报告照常入库（仓库私有）。测试工具自身及其子进程不计入。
- 2026-12-04 · 负责人：Phase 2 起主要由 Neon（Gemini）开发。Claude 或 GPT/Codex 都可以审查其他 AI 的 PR，审查通过后由审查者打 `merge-on-green` 标签（标签仍代表负责人同意，这里由负责人授权给这两位审查者）。开发机的注意事项负责人已另行提供给各 AI。
- 2026-12-04 · Claude（架构）：本机的 `gh` 登录的是负责人的账户，用它开的 PR 无法在 GitHub 上批准，所以审查结论一律以 PR 评论记录，格式见 AGENTS.md §3。
- 2026-12-04 · 负责人：授权 Claude（首席架构师）决定后续开发方向，负责人不再逐项选择技术方案。最终目标：**轻量、高性能、跨平台、低依赖、功能强**，吸收现有开源框架的长处，做一个更现代的框架，造福所有开发者。Claude 的决定照常写进本文件或 ADR 并说明理由；下载、费用、硬件、公开仓库与发布仍由负责人确认。
- 2026-12-04 · Claude（架构，按负责人授权）：签发 Phase 2 任务书 `docs/tasks/phase2-taskbook.md`。
  - 顺序：先打通 Render2D → Text → UI 核心 → 基础控件 → Gallery 的竖切，再横向扩展；公共 API 先由 Claude 写 RFC（T2-RFC-01…04）。
  - 依赖：本阶段只加文本栈四件（ADR-0005）；路径三角化先自己写剪耳法，不引入 libtess2，数据证明不够时再写 ADR。
  - Metal 后端用 Objective-C，只出现在 `src/gpu/metal/`，公共头文件仍是 C17（ADR-0012 随 T2-MTL-01 写）。没有 Mac，以 macOS CI 为准。
  - Phase 1 DoD 例外：没有非 NVIDIA 设备，Phase 1 的基准只有 R1；确认例外，R2 设备到位后补测。Phase 2 DoD 仍要求 R2，或由 Claude 写明例外。
  - Phase 1 的负责人体验验收（hello-quad）并入 Phase 2 的 Gallery 体验验收。
  - KI-030：热启动预算等 T2-BENCH-02 的启动时间分解数据出来后再定。
- 2026-12-04 · 负责人：同意下载文本栈四个依赖（FreeType 2.15.0、HarfBuzz 15.2.0、SheenBidi 3.0.0、libunibreak 8.0.1），来源为各自的官方发布。
- 2026-12-04 · Claude（架构）：T2-DEP-01 由 Claude 完成（下载许可在 Claude 的会话里给出，入库工具也是 Claude 写的）；Neon 的第一批改为 T2-GPU-01 与 T2-POC-T1。文本栈的构建配置：
  - FreeType 只编 TrueType/CFF/sfnt、PostScript 辅助、自动提示与抗锯齿光栅化。不用 zlib、LZW、`FREETYPE_PROPERTIES` 环境变量、Mac 资源分支字体与 SVG 字形。原因：Text 只加载 TrueType/OpenType 文件；渲染结果不应随机器的环境变量变化；SVG 字形 1.0 不支持。配置通过 FreeType 的定制钩子注入，上游文件不改。
  - HarfBuzz 用单文件构建，使用自带的 OpenType 字体函数，不接 `hb-ft`。是否接 FreeType 由 T2-POC-T1 决定。
  - 彩色位图字形（CBDT/sbix 的 PNG）用 libpng 还是 Wuffs，由 T2-POC-T2 决定。现阶段不引入 libpng。
- 2026-12-04 · Claude：GitHub Actions 本月额度用完（KI-032）。PR #24 在额度用完前已全绿、带 `merge-on-green` 标签，所以用负责人的 `gh` 按工作流相同的方式合并。额度恢复前，其他 PR 不这样合并：没有 CI 结果的 PR 不合并。
- 2026-12-04 · 负责人：**仓库转为公开**，以恢复 CI（公开仓库的标准 Actions 运行器免费、不限分钟，KI-032）。
  - 同意 Claude 把名称提交外部搜索服务核查（BRAND §9）。
  - 隐私"轻处理"：删除基准报告中个人程序的进程名；以后的提交用 GitHub 的匿名邮箱。旧提交中的邮箱与进程名留在历史里，负责人接受。
  - 可见性由负责人在 GitHub 设置中修改。
  - 本条取代 2026-12-01"仓库默认私有"一条，以及 2026-12-04 进程名一条中"报告照常入库（仓库私有）"的前提。
- 2026-12-04 · Claude（架构）：名称核查没有发现冲突（BRAND §9，KI-001），可以公开；商标数据库没有查成，注册商标前要做正式检索。仓库公开后的规则：
  - 基准报告只写操作系统与 GPU 驱动进程的名称，其他程序写 `(other)`（`tools/bench`，02-benchmark-spec §1）；`--keep-process-names` 只用于本机排查，结果不入库。
  - merge-on-green 不自动合并来自 fork 的 PR：标签在作者再次推送后仍然保留，而 fork 的作者不需要写权限就能推送，审查后推送的内容会在 CI 通过后被合并。fork 的 PR 由审查者看过最终提交后手动合并（AGENTS §3）。
- 2026-12-04 · Claude（架构）：**ADR-0005 转为 Accepted**，依据 PoC-T1（PR #27，Claude 审查时复跑了关键数据）。补充决策 5–13：
  - 只用 `hb-ot`；
  - HarfBuzz 用自定义精简宏；
  - 泰文等 SA 脚本在 Windows 上调用 DirectWrite 分词，Linux 暂时退回按字素簇折行；
  - 日语 CJ 默认 normal；
  - cluster level 0，字素簇边界以 libunibreak 为准；
  - 排版允许在工作线程进行；
  - 回退缓存是必需的。

  彩色字形仍待 PoC-T2。
- 2026-12-04 · Claude（架构）：**T2-GPU-01 拆成两步**。第一步是 Vulkan 设备丢失后的重建：只在后端内部实现 `device_recreate`/`device_release`，公共 API（`lnv_gpu_device_recover`）已经存在，所以不等 T2-RFC-01，现在就可以做。第二步是 2D 纹理数组与时间戳查询，要改公共头文件，在 T2-RFC-01 Accepted 之后做。
- 2026-12-04 · Claude（架构）：merge-on-green 的打标签触发从 `pull_request_target` 改为 `pull_request`（KI-036）。
  - **为什么不改策略**：GitHub 默认限制公开仓库使用 `pull_request_target`，要恢复它得放宽仓库的 Actions 安全策略；改触发器则不需要。
  - **为什么安全**：
    - 本仓库分支上来的 PR 的作者本来就能推送和合并；
    - fork 来的 PR 拿到的是只读令牌，运行前需要批准，脚本也会跳过它；
    - 作业只检出默认分支，所以运行的始终是审查过的脚本。
- 2026-12-04 · Claude（架构）：**RFC-0005 Accepted**（2D 纹理数组与 GPU 计时），它是 T2-RFC-01 的 GPU 部分，单独先出，好让 T2-GPU-01 第二步开工；Render2D 部分另写 RFC。要点：
  - 纹理维度由调用方明确指定（`2D`/`2D_ARRAY`），1 层的数组也是数组；绑定种类新增 `TEXTURE_ARRAY`，与纹理维度不匹配时是录制错误；
  - 计时用命令缓冲上的作用域（只能在渲染通道之外，为了与 Metal 一致）加上整帧的 GPU 时长，结果在帧完成后按帧号读取；稳态零分配；
  - App 的帧统计增加 `gpu_time_ns`。
- 2026-12-04 · Claude（架构）：macOS 的构建与测试（含 Metal 后端）直接放入主工作流 `.github/workflows/ci.yml`，每个 PR 都运行，不再按 `docs/tasks/phase2-taskbook.md` 原注加路径过滤。原因：仓库已公开（2026-12-04），标准 macOS 运行器免费，这样公共层与跨模块改动每次提交都能在 macOS / Metal 上得到验证（Claude 决定，2026-12-04）。
- 2026-12-05 · Claude（架构）：**RFC-0006 Accepted**（Metal 后端的公共接口：`include/lunivect/gpu_metal.h`），起因是 Neon 在 T2-MTL-01 第一个 PR（#38）里问导入接口要不要先定。要点：
  - 头文件纯 C，原生对象用 `void *` 传（ADR-0012）；导入的设备、纹理在导入时 `retain`；
  - 嵌入模式与 Vulkan 嵌入一致：录制进宿主用 `lnv_gpu_metal_set_command_buffer` 交来的命令缓冲，Lunivect 不提交、不等待，由宿主报告帧完成；嵌入设备上不能创建交换链，要画到 drawable 就每帧导入它的纹理；
  - 有 `lnv_gpu_device_restore_metal`（与 D3D11 嵌入一致）；
  - Metal 的 GPU 计时不在 T2-MTL-01 里实现：CI 的半虚拟化设备没有计数器，我们也没有 Mac，写了也验证不了（KI-038）；以后的两个候选（Apple GPU 的 stage boundary 计数器；只给整帧时长的 `GPUStartTime`/`GPUEndTime`，需修订 RFC-0005）到 T2-BENCH-02 再定。
- 2026-12-05 · 负责人：**批准下载 GameActivity**，用于 T2-AND-02（Android 窗口 PoC）。
  - 制品：`androidx.games:games-activity:4.4.2`（当时的最新正式版），来源 Google Maven（`dl.google.com/android/maven2`），许可证 Apache-2.0；POM 没有列出其他依赖，GameTextInput 已包含在内。
  - 核对：`games-activity-4.4.2.aar` 共 1 845 126 字节，sha256 `16069bb61a34e9cc7a4f6b4cef0ddb9e2f3f61fe781b282787f574f8880ba38e`，sha1 `22c432d92427c5ece24bf7a09cfcedeaf2751882`，Claude 下载后与 Maven 发布的 `.sha256`、`.sha1` 一致（2026-12-05）。
  - 内容：只有预编译静态库（arm64-v8a、armeabi-v7a、x86、x86_64，prefab 的 `game-activity` 与 `game-activity_static` 两个模块）、头文件和 Java 的 `classes.jar`，**不含 C/C++ 源码**。prefab 的 `abi.json` 写明用 NDK 23 编译、`stl` 为 `c++_shared`，所以链接它的 APK 要带 `libc++_shared.so`。
- 2026-12-05 · Claude（架构）：GameActivity 在 T2-AND-02 里的用法。
  - PoC 用 Gradle 依赖引入，并用 Gradle 的依赖校验（`gradle/verification-metadata.xml`）把它锁定在上面的 sha256 上。不把 AAR 提交进仓库。
  - 产品的 Android 平台后端是链接这个预编译库，还是从 AGDK 源码（同为 Apache-2.0）自己编译，由 PoC 的结论决定，写进 `docs/poc/results/poc-7.md`。需要考虑的因素：NDK 23 编译的 C++ 静态库与我们 NDK r30 编译的代码一起链接是否有问题、`c++_shared` 带来的体积，以及依赖是否可审计。
- 2026-12-05 · Claude（架构）：**RFC-0007 Accepted**（Render2D 公共 API，T2-RFC-01 的 Render2D 部分），T2-R2D-01、T2-R2D-02 可以开工。要点：
  - `LnvRender2D` 按 GPU 设备创建；在已打开的 GPU 帧里，用 `lnv_render2d_begin`/`end` 对一个目标录制一个 `LnvCanvas`；`end` 可以自己提交，也可以录进调用方的命令缓冲。
  - 绘制函数不返回值，错误粘在画布上，在 `end` 时报告（与 GPU 命令缓冲一致）；状态（变换、裁剪、不透明度、混合、像素对齐、图层）共用一个栈，统一用 `lnv_canvas_pop` 出栈。
  - 颜色用 `LnvColor8`（sRGB，非预乘）；在 sRGB 编码空间混合和插值渐变（与 CSS 一致）；默认像素对齐。
  - 图集图片是生成式句柄，不保留 CPU 副本：设备丢失后画成透明，等所有者重新上传（RFC-0001）。
  - 路径借用调用方数组（`LnvPathData`），剪耳三角化；自交轮廓的填充语义是 Phase 2 的已知限制。
  - 字形绘制的公共函数留给 RFC-0008（T2-RFC-02，Text），本 RFC 只定内部要求。
  - Core 新增 `LnvInsets` 和 `core/path.h`（路径数据类型）：Text 要用同样的类型输出字形轮廓，SVG 以后也要用，它们都不应依赖 Render2D。
- 2026-12-05 · Claude（架构）：**RFC-0008 Accepted**（Text 公共 API，T2-RFC-02），T2-TEXT-01 可以开工；它也定下了 T2-R2D-03 的 `render2d_text.h`。回答了 ADR-0005 留下的问题：
  - **对象与线程**（决策 10）：引擎是系统对象；字体集合是不可变快照，用引用计数；排版结果不可变。排版可以在任意线程并发进行，引擎的缓存内部加锁；光栅化和取轮廓只在属主线程（FreeType 不跨线程）。
  - **行高**（决策 12）：取 `hhea`，设置了 `USE_TYPO_METRICS` 时取 `OS/2`；每行的上升、下降、行距分别取该行字体的最大值后相加，不取整、不设下限；`line_height > 0` 时为首个样式字号的倍数，按 half-leading 平分。
  - **日语 strict**（决策 8）：`LNV_TEXT_LINE_BREAK_STRICT`。
  - **自定义分词器**（决策 7）：不提供；Linux 上 SA 脚本按字素簇折行是已知限制。
  - 排版以 DIP 为单位，与 DPI 无关；光栅化按物理像素进行，提示方式由 Render2D 按内容缩放选择。
  - 彩色字形的光栅化模式在 PoC-T2 之后修订加入；macOS、Android 的系统字体随各自平台的任务。
- 2026-12-05 · Claude（架构）：**正式 Android 平台后端从 AGDK 源码编译 GameActivity**，依据 PoC-7（T2-AND-02，PR #47，`docs/poc/results/poc-7.md` §6）。
  - 做法：GameActivity 与 GameTextInput 的 C/C++ 和最小 Java 源码（AGDK，Apache-2.0，锁定 tag）按 `tools/deps` 流程入库，登记 `third_party/MANIFEST.json`；用 NDK r30 + `c++_static` 编译，与 `CMakePresets.json` 的 Android 预设一致。
  - 理由（实测）：
    - Google Maven 的 AAR 只有 NDK 23 预编译的静态库，强制要求 `c++_shared`；`libc++_shared.so` 占 Release 原生库的 82.8%（1.36 MiB 原始，455 KiB 压缩）；
    - 预编译库无法用 ASan 插桩，而且依赖旧 libc++ 的兼容符号，以后升级 NDK 有断裂风险；
    - 源码入库也满足依赖可审计的要求。
  - 兼容路径：宿主应用已经自带 `c++_shared` 版 GameActivity 时，Lunivect 的 Android 适配层只依赖 GameActivity 的 C 接口，可以链接宿主提供的那份（PoC-7 验证过这条路）。
  - 时间：正式 Android 平台后端属于 Phase 3–4（11-cross-platform），任务编号由 Phase 3 任务书定。下载 AGDK 源码时仍需负责人批准。PoC-7 §5 的四条输入法注意事项（UTF-16 索引、全量快照、退格双路径派发、`ime_insets`）是这个任务的输入。
- 2026-12-05 · Claude（架构）：**RFC-0009 Accepted 并实现**：`gpu.h` 新增 `lnv_gpu_current_frame`、`lnv_gpu_completed_frame`。
  - 起因：审查 PR #50 时发现 GPU 之上的模块拿不到帧号和已完成帧，只能推测，Render2D 图集因此可能过早复用空间（KI-040）。
  - 规则：管理 GPU 会读的内存的模块，记下使用时的 `current_frame`，等 `completed_frame` 到达后再复用；不再根据上传环的分配推测帧。不在属主线程时两者都返回 0（保守）。
- 2026-12-06 · 负责人（Claude 记录）：**Studio 改为独立项目，Phase 3/4 改走 Opus 路线**。
  - Studio（可视化设计器）不在框架的关键路径上，也不再是 1.0 的条件。框架只保证它需要的架构：元数据、Layout 格式，以及预览用的同一套渲染与布局。Layout v1 冻结之后再开工。
  - Phase 3：Audio（播放、Hi-Fi 直通、变速变调）、Media 的音频部分、Opus 所需控件（虚拟化列表、菜单、对话框、TabView、SplitView）、Layout v1 冻结、`layoutc`、`.lnvlb`、热重载；Opus 开始迁移。
  - Phase 4：Animation 时间线、Windows UIA、LSP、Media 的视频部分、Game2D、Rhythm；Opus 迁移完成（原为 Phase 5）。
  - 原先为 Studio 前移到 Phase 3 的 TreeView、PropertyGrid、DockSpace、CodeEditor 回到 Phase 5。
  - 改动见 `ROADMAP.md`、`docs/validation/01-reference-apps.md`、`docs/architecture/01-product-positioning.md`。
- 2026-12-06 · 负责人（Claude 记录）：**Neon 持续工作，分工按各自的额度调整**。
  - Neon 提交 PR 后不等审查，按 `TASKS.md` 的任务队列接着做；规则写在 AGENTS.md §3 第 7 条（最多 3 个待审 PR、叠加分支、何时停下来问）。
  - RFC 仍由 Claude 写，例外：T2-RFC-04（Animation）由 Neon 起草、Claude 审定，审定通过之前不能实现。以后的 RFC 也可以这样分工，由 Claude 在任务表里注明。
  - Claude 的审查按批进行：一次看完队列里的几个 PR；只在 GPU 后端、并发或内存模型有风险的改动上在本机硬件复跑，其余以 CI 结果为准。
- 2026-12-06 · Claude（架构）：**RFC-0010 Accepted**（Animation 公共 API，T2-RFC-04，PR #59，由 Neon 起草、Claude 审定），合并后 T2-ANIM-01 可以开工。要点：
  - **颜色插值默认空间**：零值 `0` 为 `LNV_ANIM_COLOR_OKLAB`（依据 `docs/multimedia/01-time-and-clocks.md §7.1`），并定义 `LNV_ANIM_COLOR_SRGB = 1u`（sRGB 编码空间，与 Render2D 渐变及 CSS 一致）与 `LNV_ANIM_COLOR_LINEAR_SRGB = 2u`，三种均按预乘 alpha 插值；颜色弹簧在所选空间的预乘坐标中独立求解并判断收敛。
  - **句柄类型标签段**：Animation 使用 `0x70–0x7F`（`LNV_HANDLE_TAG_ANIM = 0x71u`），已登记到 `docs/architecture/07-memory-and-lifetime.md §1`。
  - **弹簧参数规则**：`LNV_ANIM_SPRING` 接受 `speed` 缩放经过时间，忽略 `duration_ns` 与 `easing`；同时提供关键帧返回 `LNV_ERR_INVALID_ARGUMENT`。
  - **按时钟活跃查询与多窗口模型**：`lnv_anim_driver_is_active(driver, clock)` 按 `LnvAnimClock` 区分且 `DELAYED` 不算活跃（避免暂停媒体时因 `CONTENT` 槽上的动画导致宿主按刷新率空转，满足 B-IDLE 零唤醒）；每个窗口独立持有一个 `LnvAnimDriver`；`lnv_anim_state` 对无效/过期句柄返回 `LNV_ANIM_STATE_INVALID`；`lnv_anim_seek` 同步触发 `on_update`。
- 2026-12-07 · Claude（架构）：**彩色字形方案与 T2-R2D-03 的两项公共接口**（依据 PoC-T2，PR #65；Neon 在 HANDOFF 里的提问）。
  - **ADR-0005 决策 4 确定**：
    - 彩色字形由 Text 自己光栅化：COLRv1/COLRv0 用 FreeType 的绘制树接口和 `src/text/` 里的 CPU 合成器；CBDT/sbix 用 HarfBuzz 取 PNG 字节，交给 Image 解码。
    - 不用 DirectWrite/Direct2D：Windows 10 不支持 COLRv1，常用字号下慢 6–18 倍，也不能跨平台。
    - HarfBuzz 定义 `HB_NO_PAINT`，保留 COLOR 与 BITMAP。
    - Text 可选依赖 Image（补充决策 14）。彩色字形的接口在 T2-TEXT-02 前由 Claude 修订 RFC-0008。
  - **Render2D 找到引擎**：`text.h` 增加 `lnv_text_layout_engine` 和 `lnv_text_engine_context`，不给 `lnv_canvas_draw_text_layout` 加引擎参数，因为排版结果本来就知道自己的引擎。
  - **字体面 ID 在 Context 内唯一**：
    - 编号来自 Core 新增的 `lnv_context_next_id`，所以多个引擎可以共用一个字形缓存。
    - 没有采用 Neon 建议的进程级原子计数，因为那是可变的全局状态，违反 ADR-0007 决策 1。
    - 引擎与 Render2D 属于不同 Context 时，画字函数记录 `LNV_ERR_INVALID_ARGUMENT`。
  - **字形统计字段**：`LnvRender2DStats` 末尾加 `glyph_cache_hits`、`glyph_cache_misses`、`glyph_paths`（RFC-0007 §九）。
- 2026-12-07 · Claude（架构）：**RFC-0008 彩色字形修订**（T2-TEXT-02 开工的前提；依据 ADR-0005 决策 4、14–16）。
  - **接口**：
    - 新增 `LNV_GLYPH_RASTER_COLOR`，输出预乘 sRGB 的 RGBA8；
    - `LnvGlyphRasterDesc` 加前景色和调色板，`LnvGlyphBitmap` 加格式和标志；
    - 新增 `lnv_font_face_has_color` 和五个上限常量（深度、节点数、停止点、临时缓冲、位图档尺寸）。
  - **Emoji 呈现方式**：按 UTS #51 判定字素簇是 Emoji 呈现还是文本呈现，Emoji 呈现先找彩色字体。`Emoji_Presentation` 数据由 Unicode 17.0.0 的 `emoji-data.txt` 生成。负责人 2026-12-07 确认下载：只下载这一个文件，来源 `https://www.unicode.org/Public/17.0.0/ucd/emoji/emoji-data.txt`，许可证 Unicode License v3，SHA-256 记在生成的文件里。
  - **Render2D**：
    - 前景色只在字形真的用到时才进缓存键；
    - 彩色字形不染色，只乘 alpha，任何字号都是位图；
    - 单个坏字形不让整帧失败：先退回灰度，还不行就不画，只记一次警告。
  - **字体面归属**：字体面只能交给创建它的引擎光栅化（来自 PR #67 的审查）。
- 2026-12-07 · Claude（架构）：**ADR-0004 Accepted**（依据 PoC-3，PR #73；实测限于 Windows 11 26300 预览版、单屏、模拟输入）。
  - Phase 2 桌面继续只用 `sdl3` 后端，不做完整的 `win32` 后端。
  - `sdl3` 后端打开内联组合（`SDL_HINT_IME_IMPLEMENTED_UI="composition"`，传真实光标偏移），即 KI-047，现在就修。
  - Windows 自定义标题栏在 `sdl3` 后端里用窗口子类实现；声明标题栏区域的公共接口放进 RFC-03 的 App 增补。
  - 精确输入时间戳走单独的 Raw Input / HID 线程（PoC-8），与窗口后端无关。
  - 重新评估 `win32` 后端的条件写在 ADR-0004 决策 8。
- 2026-12-08 · Claude（架构）：**RFC-0011 Accepted**（T2-RFC-03：UI 核心 API、控件元数据格式、App 承载 UI；负责人同日要求现在写）。
  - **节点函数都带 `LnvUi *`**：从句柄找回 UI 需要全局表，违反 ADR-0007 决策 1。
  - **运行时不解析元数据 JSON**：注册控件用 C 描述表，由 metagen 从 `metadata/widgets/*.json` 生成；单一真相来源仍是 JSON。
  - **ID 稳定**：内置控件、属性、事件的数字 ID 记在只追加的 `metadata/ids.json`，跨版本不变。
  - **主题规则按名字引用控件和属性**：主题要跨 UI 共享，自定义 ID 在每个 UI 里分配；应用主题时解析一次。
  - **句柄标签**：Render2D 0x30–0x37，UI 0x38–0x3F（07-memory 随之修订）。
  - **Phase 2 不缓存子树显示列表**：静止时不画，已满足 B-IDLE；等 BENCH-02 数据再决定。
  - **自定义标题栏**（ADR-0004 决策 6）：区域由 UI 节点的 `windowChrome` 属性声明，Platform 通过命中测试回调交给系统，App 负责接线；新增任务 T2-PLAT-03。
  - **Core**：`LnvSystemCursor` 从 `platform.h` 移到 `core/event.h`（值不变），新增 `LnvWindowHit`，因为 UI 不依赖 Platform。
- 2026-12-08 · Claude（架构）：**热启动预算拆成两项**（KI-030，依据 PR #76 的 30 次热启动分解；`docs/performance/01-budget.md` §2）。
  - 开发机（R1，带 4 个虚拟显示适配器）上，`D3D11CreateDevice` 占热启动的 76%–90%（220–240 ms），Lunivect 比同机基线程序只多 20.5 ms。驱动的耗时不受框架控制，拿它考核框架没有意义。
  - **热启动（框架增量）**：应用中位数减去同机基线程序中位数，≤ 50 ms，作为考核项。
  - **热启动（绝对）**：≤ 150 ms（R2）/ ≤ 100 ms（R1）不变，只在没有虚拟显示适配器的参考机上考核，其他机器只报告。
  - **不做并行初始化**：最多只能藏住约 40 ms，还要把设备创建挪到工作线程。等 Gallery 的启动数据出来、并且框架增量超标时再议。
  - **下一步**：先在开发机上对比"NULL 适配器"和"显式选择高性能适配器"的设备创建耗时；如果后者明显更快，App 改为显式选择（不涉及公共 API）。干净机器的复测是负责人的项（R2 设备，KI-029）。
- 2026-12-08 · Claude（架构）：**RFC-0011 修订**（审查 PR #80 时发现的两处缺口）。
  - `lnv_platform_open_url` 不再放行 `file:`：Windows 上 `SDL_OpenURL` 走 ShellExecute，`file:` 指向可执行文件会被运行，指向 UNC 路径会泄露 NTLM 凭据。打开本地文件以后另设按路径校验的函数。
  - 补上 `lnv_platform_window_minimize`/`maximize`/`restore`/`is_maximized`：App 的三个窗口命令要用，初版漏了。
- 2026-12-09 · Claude（架构）：**悬停和按下状态作用于整条祖先链**（RFC-0011 §7.2 修订，审查 PR #86 时发现）。
  - 初版只写了"缓存命中结果，用来设置 `hover` 状态"。PR #86 按字面只给最深的命中节点设 `hover`/`pressed`：Button 里放 Text 时，指针落在 Text 上，Button 既不显示悬停也不显示按下；控件也改不了这两个由 UI 管理的状态位。
  - 定为：`hover` 设在命中节点和所有祖先上（同 CSS `:hover`），`pressed` 同理（同 CSS `:active`）；`POINTER_ENTER`/`POINTER_LEAVE` 仍是直接事件，对悬停链上进出的每个节点各发一次，先离开（由深到浅）再进入（由浅到深）。
  - 代价：命中结果变化时只改动新旧祖先链不重合的部分，在同一个控件内移动不会让祖先的样式变脏。
- 2026-12-09 · Claude（架构）：**弹出层内容从锚点继承；标题栏命中沿祖先链判定**（RFC-0011 §10、§15.2 补充，审查 PR #88 时发现）。
  - 弹出层：PR #88 把打开的 `content` 当成没有父节点的独立树，可继承属性、主题和方向都退回默认值，RTL 应用里的菜单会变成 LTR，深色面板里的下拉框用回浅色主题。定为：继承值、主题作用域和 `enabled` 按"父节点是锚点"来取，没有锚点时取根节点；`hover`/`pressed` 链和事件路由仍在 `content` 结束。
  - 标题栏：PR #88 只看最深的命中节点，标题栏里的标题文字会挡住拖动。定为：从命中节点向上，先遇到 `windowChrome` 不为 `none` 的节点就返回它的值，先遇到可聚焦节点就返回 `CLIENT`，纯展示节点不挡拖动。
- 2026-12-09 · Claude（架构）：**新增 `lnv_ui_find_command`**（RFC-0011 §7.4 修订，PR #89 的待决定项）。§15.2 要求 App 预先注册 `window.minimize`/`maximize`/`close`，但 C 代码拿不到这些句柄，标题栏按钮绑不上。按名字查找，可见范围与快捷键匹配相同：从 `scope` 沿祖先向上找同名命令，最后找全局命令；禁用的命令也能找到。Phase 3 的 Layout 语言也需要它。
- 2026-12-09 · 负责人：**4 GB 以下的下载不用再问**，以免负责人不在时进度卡住。AI 直接下载，只用官方源或其官方镜像，下载后核对官方 SHA-256 并记进 `HANDOFF.md`；4 GB 以上仍要先问。新增运行时依赖仍要先写 ADR（AGENTS.md §2 第 7 条不变）。AGENTS.md §3 第 7 条已同步修改。
- 2026-12-09 · Claude（架构）：**T2-UI-02 的四处接口决定**（RFC-0007、RFC-0011 修订；前三处是 Neon 在 T2-UI-02 PR 3 开工前提出的，第四处是审查 PR #91 时发现的）。
  - `lnv_render2d_image_size`：采用 Neon 的方案 A。`Image` 控件要用图片尺寸测量、按 `fit` 缩放，UI 又不能包含 Render2D 的内部头文件。Phase 2 里 1 像素按 1 DIP 计算。
  - `LnvUiDesc::fonts` 加上 `lnv_ui_set_fonts`：采用方案 A。不加的话，应用没法全局内嵌字体；macOS、Android 的 CI 上也测不了真实字形，含文字控件的 Golden 在各平台不一致。
  - Canvas 的绘制回调：采用方案 A，改名为 `lnv_ui_canvas_set_draw`，因为 `lnv_canvas_*` 是 Render2D 画布的前缀。另加 `lnv_node_invalidate_render`，应用数据变了要靠它请求重画。不用 `DRAW` 事件：事件是给输入和状态变化用的，绘制期间不能修改。
  - 外观变体走主题：Button 的 `variant` 由控件映射成同名样式类，颜色由主题规则给出。PR #91 在 `lnv_ui_draw` 里特判 Button、在控件代码里写死颜色，应用的主题改不了变体，按钮里的图标也要单独处理前景色。
- 2026-12-09 · Claude（架构）：**附加属性可以设在任何节点上**（RFC-0011 §4.2 修订，审查 PR #95、#96 时发现）。初版只允许在父节点声明了该附加属性时设置，所以"创建 → 设 `Grid.row` → 挂到 Grid 上"会返回 `INVALID_ARGUMENT`；Gallery 要绕开，SKILL.md 还把"先挂再设"写成了给 AI 的硬性规则。改为：任何节点都能设，类型照常校验，只在父节点声明它时生效，换父节点时保留。Phase 3 的 Layout 语言也是先给属性后建父子关系。
- 2026-12-09 · Claude（架构）：**RFC-0014 Accepted**（PR #103，Phase 3 控件与 `LnvListModel`）：注册组定名为 `LNV_WIDGETS_EXTENDED`（`0x4u`，遵循 R-18）；仅提供 `LnvListModel` SPI（增加可选 `index_of_key` 以支持 `RESET` 后按键重映射选择/焦点/锚点）；`ListView` 复用 `scrollOffset`（`Point`），分配口径分两层（自身机制零分配、带文字行 1 万行来回滚动活跃字节不增长，排版对象复用记入 `TD-019`）；`SplitView.minSize`/`maxSize` 为 `Length`（48 dp / `auto`）；`LnvPopupDesc` 追加 `LNV_POPUP_SCRIM`（取主题 `color.scrim`）并取消 `Dialog.scrimColor`；明确 `ListView`/`TabView` Phase 3 语义树范围与 `MenuItem.submenu` 非持有语义。
- 2026-12-09 · Claude（架构）：**ADR-0013 Accepted**（PR #102，Audio 设备后端采用 `miniaudio 0.11.26` 低层 `ma_device` + `MA_NO_DECODING`，约 +156 KiB；WAV/FLAC/MP3 解码归属 Media 并使用独立 `dr_libs`，约 +196 KiB，具体分层由 ADR-0015 定；`BITPERFECT` 严格核对 `internalFormat`/声道/采样率与直通转换器并配单测，不静默降级；硬件时钟与 macOS hog 补丁按平台分文件藏在 SPI 后并加编译期断言；Linux 原生 PipeWire 记入 `TD-018`）。
- 2026-12-09 · Claude（架构）：**ADR-0014 Accepted**（PR #104，变速变调采用 `Signalsmith Stretch 1.4.0` + `signalsmith-linear 0.6.4`（MIT，+69.5 KiB，单内部 C++17 TU，入口 `try/catch (std::bad_alloc)` 转 `LNV_ERR_OUT_OF_MEMORY`，仅非实时线程配置，测试替换全局 `operator new`/`delete` 并钩住 `malloc` 证 `process()` 零分配）；FFT 采用 `KISS FFT 131.2.0`（BSD-3-Clause，+8.0 KiB，挂接 `LnvAllocator`，`PFFFT` 记入 `TD-020`）；`xiph/ogg+opus+vorbis` 归属 Media 并由 `LNV_MEDIA_CODEC_OPUS`/`LNV_MEDIA_CODEC_VORBIS` 控制，vorbis 锁定含 `2026-08-04` UAF 修复提交，AAC/ALAC 留待 ADR-0015）。
- 2026-12-09 · Claude（架构）：**RFC-0012 Accepted**（PR #106，Audio 模块公共 API，`docs/rfc/0012-audio-api.md`）：
  - **未决问题 1（Stretch 模式范围）**：`Signalsmith Stretch` 在 `STANDARD` 与 `CREATIVE` 下均允许，在 `BITPERFECT` 与 `LOW_LATENCY` 下返回 `LNV_ERR_PRECONDITION`；`CREATIVE` 与 `STANDARD` 的区别在于 `CREATIVE` 支持低延迟设备配置同时挂接 Stretch。
  - **未决问题 2（`BITPERFECT` 下只读 `LnvAudioTap`）**：允许，须满足三条条件：拷贝在整数样本写入设备缓冲之后进行；浮点转换只在 Tap 自己的环内做；`is_bitperfect` 保持 `true` 且 Tap 只能挂在主总线上。
  - **未决问题 3（事件派发）**：全部 `on_event` 事件只在属主线程 `lnv_audio_output_poll` 中派发。
  - **其他关键定稿**：流槽位为固定数组 `LNV_AUDIO_MAX_STREAMS` + 原子代数读，且 `stream_destroy`/`output_close` 前提为 feeder 已停（Debug 原子在途计数断言）；`seek_reset` 锁存写游标防新帧丢失；内容时钟用每流历史环插值保证 200 ms 高延迟变速误差 `< 10 ms`；取消 `S24_IN_32` 改为 `LnvAudioSpec::valid_bits` 并定义 bit-perfect 为样本值不变（仅允许无损补零加宽容器）；新增 `lnv_audio_output_set_hardware_volume` 与 `has_hardware_volume`；Android Phase 3 `BITPERFECT` 返回 `LNV_ERR_UNSUPPORTED`（登记 `feature-matrix.md`），macOS `BITPERFECT` 仅放行 `≤ 24` 位整数并核对 hog/采样率/物理格式，Linux 仅 `hw:` 算数；`LnvAudioDeviceInfo::id` 扩至 256 字节（超长跳过并记警告）；`tap_read_*` 统一为 `[owner-thread]`；`07-memory-and-lifetime.md` §1 同步将 `0x60–0x6F` 拆分为 Audio `0x60–0x67` / Media `0x68–0x6F`；重采样器选定 SpeexDSP（质量目标 ≤ ±0.05 dB / ≥ 100 dB，入库前另写 ADR）。
- 2026-12-09 · Claude（架构）：**ADR-0015 Accepted**（PR #105，Media 音频解码四层边界、自研只读元数据解析器、输入硬上限与零链接验证，`docs/adr/0015-media-audio-layers-and-metadata.md`）：
  - **四层边界**：Layer 1 `dr_libs`（WAV 含 RF64 / FLAC / MP3）→ Layer 2 `xiph`（Ogg Opus / Vorbis）→ Layer 3 平台框架（Win MF 延迟加载、macOS `AudioFileOpenWithCallbacks` + `ExtAudioFileWrapAudioFileID`、Android API 28+ `AMediaDataSource`/`setDataSourceCustom` 与 API 26–27 仅 fd `setDataSourceFd`；能力一律运行时探测）→ Layer 4 动态 FFmpeg 留待 Phase 4–5（Phase 3 不加空转 `LNV_MEDIA_FFMPEG` 开关，在 `feature-matrix.md` 登记 `not started`）。
  - **自研元数据**：不引入 TagLib、Media 不依赖 Image；ID3v2 编码 0 与 ID3v1 除转 UTF-8 外保留原始字节与旧式 8 位编码标志由应用按代码页解码；串接 Ogg 时长报告 `0`（未知），Opus 时长减去 `pre-skip`（具体 API 归 `RFC-0013`）。
  - **输入上限确定性规则**：流式源取消 4 GiB 上限（保 RF64）；流参数 0 声道/0 采样率返回 `INVALID_DATA`，>8 声道或不在 8k–384k Hz 返回 `UNSUPPORTED`，总帧数/溢出返回 `LIMIT_EXCEEDED`；`read_frames > 65536` 短读返回最多 65536 帧；元数据区分保留字节（单封面 ≤ 16 MiB、封面总计 ≤ 32 MiB/8 张、文本总计 ≤ 1 MiB）与读取字节（可 seek 跳过不计入，超大 ID3v2 跳至音频开头），单项超限仅跳过并置 `truncated` 返回 `LNV_OK`。
  - **零链接门禁**：三桌面平台 CI 各配独立 `LNV_ENABLE_MEDIA=OFF` 任务，以链接器 map 文件（`/MAP`、`-Wl,-Map=`、`-Wl,-map,`）验证零 `lnv_dr_libs`/`lnv_ogg`/`lnv_opus`/`lnv_vorbis`/`src/media/` 目标文件（并在 `ON` 构建反证），保留导入表/`DT_NEEDED`/`otool -L` 检查动态依赖。
- 2026-12-09 · Claude（架构）：**ADR-0016 Accepted**（PR #108，Audio 高质量重采样器选型，`docs/adr/0016-audio-resampler.md`）：选定官方 **`SpeexDSP 1.2.1` tarball**（SHA-256 `8c777343e4a6399569c72abc38a95b24db56882c83dbdb6c6424a5f4aeb54d3d`，仅入库含 `os_support.h` 在内的 7 个文件，`BSD-3-Clause`，+11.0 KiB SSE2），默认质量档 `Q=8`；包裹 TU 先 `#include <stdint.h>` 再 `#include "resample.c"`，不打上游补丁；**不定义 `OUTSIDE_SPEEX`**，经 `os_support.h` 的 `OVERRIDE_SPEEX_*` 宏 + 16 字节大小前缀头 + 属主线程短生命周期线程局部 `LnvAllocator *`（Debug 断言非音频实时线程）路由全部堆分配，零 `speex_*` 符号导出；复现程序与原始输出入库至 `tools/bench/bench_speex_resampler.c` 与 `reports/2026-12-09-adr0016-speexdsp/`。
- 2026-12-09 · Claude（架构）：**RFC-0013 Accepted**（PR #109，Media 音频解码、元数据解析与流桥接公共 API，`docs/rfc/0013-media-audio-api.md`）：
  - **未决问题 1（Feeder 线程模型与定时等待）**：采纳每活跃 feeder 一条独立轻线程（不占 `LnvJobExecutor`）+ `LNV_MEDIA_FEEDER_MANUAL`；环满时 feeder 线程用**定时等待**（按环内剩余时长一半计算并钳位），仅属主线程在 `seek`/`queue_next`/`destroy` 时通过条件变量唤醒，音频实时线程永远不发信号。
  - **未决问题 2（无缝切换旧解码器交接与边界）**：采纳 `lnv_media_audio_feeder_take_finished(feeder, &out_decoder, &out_boundary_frame, &out_boundary_ns)`；删去 `queue_next` 的边界输出参数，改为在真实切换时刻按流 content 时间记录并通过 `take_finished` 返回，旧解码器与源由应用销毁。
  - **其他关键定稿**：`feeder_seek` 改为异步零 IO（仅支持 `LNV_MEDIA_SEEK_EXACT`）；`LnvMediaReader` 增加可选线程安全 `cancel` 回调，后台解码/IO 错误停止推送并调用 `mark_eos` 于 `last_decode_error` 上报；解码器挂载 feeder 期间应用禁调（Debug 断言）；明确 MP3（`dr_mp3` LAME/Xing）、AAC/ALAC（`iTunSMPB`/`elst`）与 Opus（`pre_skip` + 末页 `granulepos`）无缝裁剪规则；Windows Layer 3 MF 容忍既有 STA（`RPC_E_CHANGED_MODE`）且 `MFStartup`/`MFShutdown` 引用计数管理；Opus 默认应用 `output_gain` 且 `R128_*` 相对其后电平；禁止有损整数变窄（返回 `INVALID_ARGUMENT`）；`LnvMediaAudioFeeder` 置独立 TU 仅在 `LNV_ENABLE_AUDIO=ON` 编译，支持 `MEDIA=ON` + `AUDIO=OFF` 独立构建；多值标签首值入字段、其余入 `extra_tags`，封面类型 `0..20` 原样透传。
- 2026-12-09 · Claude（架构）：**RFC-0015（Layout v1）未决问题 OQ-1–OQ-5 与 `RFC-0011` §9 路径修订决定**（PR #112 审查）：
  - **OQ-1（`lnv_ui_find`）**：保留 3 参数签名并扩展 `'/'` 分段查找，新增 `lnv_node_name`；`lnv_node_set_name` 新增拒绝 `'/'`，`""` 维持与 `NULL` 相同（清除名称）。
  - **OQ-2（命名处理器）**：`lnv_ui_register_handler` 重名返回 `LNV_ERR_ALREADY_EXISTS`。
  - **OQ-3 与 `RFC-0011` §9 路径修订**：`Repeat` 走路径协议，同时正式修订 `RFC-0011` §9 路径文法为 `path = ident , { "." , ident | "[" , index , "]" }`（`index` 为 `0` 或无前导零十进制数 `<= INT32_MAX`，每个 `[i]` 计入 16 段上限，总长 ≤ 256 字节）；`LnvStore` 以 `.` 与 `[` 为段边界做校验与前缀通知；增删重排通知 `<items_path>`，单字段变更通知完整路径。
  - **OQ-4（v1 边界裁剪）**：集合过滤、ICU 复数、`Storyboard` 不进 v1；组件参数默认值与 `{ Slot; }` 插槽进 v1（同步写入 `docs/layout/01-layout-language.md` §14）。
  - **OQ-5（冻结时机）**：`specs/layout.ebnf` 标 `Normative` 与 `ADR-0006` 转 `Accepted` 放在 `T3-LAY-01` PR 中随 Lua 5.4/5.5 兼容测试一并提交。
  - **其余定稿**：`.lnvlb` 中 `ENUM`/`FLAGS` 按值名存字符串池索引并实例化时按 `value_names` 重映射；整数溢出报求值错；`uses` 静态链接为自包含 `.lnvlb` 且 `load_binary` 忽略 `desc->fs`。
- 2026-12-09 · Claude（架构）：**RFC-0015 与 ADR-0006 语法部分 Accepted，`specs/layout.ebnf` 冻结为 v1.0 `Normative`**（PR #112 复审通过 + `T3-LAY-01` 落地）：确认 `.lnvl` v1 语法、无损绿红 CST 与 Lua 5.4/5.5 兼容校验门禁。
- 2026-12-10 · Claude（架构，按负责人授权）：**审定通过 Phase 4 任务书 `docs/tasks/phase4-taskbook.md`（v1.0，PR #123）**：确立批次 0 先行 `PoC-8`/`PoC-9`、修订 `ADR-0008`（补齐软解回退与 Linux 无 FFmpeg 基线、全 runner 免专利 CI 测试视频与跨图形 API 零拷贝矩阵）、新增 `ADR-0017` 与 `RFC-0016`–`0020`（含 `specs/lnvpak-format.md`），将 Media 视频拆分为 `T4-MED-02/03/04` 并去耦 `ANIM-02`，`T4-G2D-01` 仅依赖 `T4-RFC-03`，`T4-A11Y-01` 首 PR 先验证 Windows CI UIA 客户端测试可行性；`ROADMAP.md` 中 Phase 4S（1.0 稳定化，R-01）与 Opus 外部仓库迁移（R-18）继续保持待定。
- 2026-12-10 · Claude（架构）：**RFC-0016 Accepted**（PR #126，Animation 时间线 / Storyboard 公共 API 扩展 `RFC-0010`，`docs/rfc/0016-animation-timeline-api.md`）：不可变原子引用计数 `LnvStoryboard` + `LnvStoryboardBuilder` + `LnvTimeline` 生成式句柄（`LNV_HANDLE_TAG_TIMELINE = 0x72u`，记入 `07-memory-and-lifetime.md` §1）；OQ-1 采纳跨多完整周期合并跳过（`LNV_TIMELINE_MARKER_COALESCED`）+ 256 上限截断保留最新并标于首条事件；OQ-2 采纳 `reduced_motion` 下非 `ESSENTIAL` 有限时间线直达终态前按序触发全部剩余标记；OQ-3 采纳 `lnv_timeline_sync_clock` 并以显式 `LNV_TIMELINE_EXTERNAL_SYNC` 隔离出 `step_clock`/`is_active`/`next_deadline_ns`；补齐末端迭代下标钳位、解析后 `(target_id, prop_id)` 预计算仲裁、`ABSOLUTE_CLOCK` 变速重锚公式与跨线程 `LnvAllocator` 线程安全前提。
- 2026-12-10 · Claude（架构）：**ADR-0008 Accepted**（PR #127，Media 视频后端分层、软解回退与 Linux 基线、CI 测试视频及跨图形 API 零拷贝矩阵，`docs/adr/0008-media-backends.md`；对外发布前专利/法律边界仍由负责人审查）：OQ-1 采纳内置 `videolan/dav1d 1.5.5`（`BSD-2-Clause` + AOMedia Patent License 1.0，独立入库 PR，纯 C `HAVE_ASM=0` 起步，CMake 适配放外层不改上游源码，`LNV_MEDIA_CODEC_AV1` 默认随 Media 开启但四平台 Release 增量超 600 KiB 须重议默认值，`n_threads <= min(4, 核数)` 且 `max_frame_delay = 1` 固定并记入 `08-threading.md`），Phase 4 自研解封装器仅做 IVF + MP4 `av01`（WebM 记入 `TD-021`）；OQ-2 采纳 Phase 4 仅做同 API 零拷贝（MF×D3D11 单切片中转、VT×Metal、Android `AMediaCodec`×Vulkan），MF×Windows Vulkan 先走 CPU 上传并将单切片共享纹理互操作记入 `TD-022`；OQ-3 采纳 `tests/media/fixtures/` 100% 程序合成免专利 AV1 样本（GOP=15、附编码器/版本/参数脚本与 SHA-256），Windows/macOS 另由系统编码器现场合成短片回归硬解。
- 2026-12-10 · Claude（架构）：**RFC-0017 Accepted**（PR #128，无障碍平台桥 Windows UIA 与语义树增补，扩展 `RFC-0011` §11，`docs/rfc/0017-a11y-uia-and-semantics.md`，不新增 `modules.json` 依赖边）：OQ-1 采纳 Windows UIA 桥归属 `src/app/`（`src/platform/` 仅保留最小 `WM_GETOBJECT` 钩子，同步修订 `phase4-taskbook.md` `T4-A11Y-01` 范围）；OQ-2 采纳 UIA Provider 仅经 `ProviderOptions_UseComThreading` 在 UI 线程执行、禁用 `SendMessageTimeoutW` 跨线程封送；OQ-3 采纳 `ITextProvider`/`ITextRangeProvider` 覆盖单行 `TextField` 并补齐 `Character`/`Word`/`Document` 三种文本单位；补齐 UI 线程 STA 套间规则（`OleInitialize` 配对释放，遇 `RPC_E_CHANGED_MODE` 桥保持关闭并经 `lnv_window_a11y_active` 如实上报，与 `RFC-0013` §3.5 Media MTA 容忍规则互补，嵌入式宿主非 STA 调用返回 `LNV_ERR_PRECONDITION`）以及桥层 DIP ↔ 屏幕物理像素双向坐标换算（跨显示器动态取缩放，含 150% DPI 测试）。
- 2026-12-10 · Claude（架构）：**ADR-0017 Accepted**（PR #133，Phase 4 工具链与可选扩展依赖选型，`docs/adr/0017-lsp-subtitles-pak-and-game2d-deps.md`；Phase 4 除 `ADR-0008` 的 `dav1d` 外不新增任何第三方依赖）：OQ-1 采纳 **1A**（`tools/lnvl-ls/` 自研受限 C17 JSON + JSON-RPC 2.0，LSP 3.17 协商 `positionEncoding` 优先 `utf-8` 退回 `utf-16` 换算并配 emoji 单测，整数 `id` 按 `int64_t` 精确解析）；OQ-2 采纳 **2A**（Phase 4 Media 仅自研 SRT/WebVTT 解析，排版绘制归调用方 `VideoView`，Media 不依赖 Text/UI，`libass` 留 Phase 5+ 可选扩展）；OQ-3 采纳 **3A**（`.lnvpak` v1 仅 `NONE` 无压缩，预留压缩字段；由 `RFC-0020` 在 Core 新增公共函数 `lnv_crc32c` 并将 Layout 的 `lnvl_crc32c` 实现迁入 `src/core/`，`.lnvlb` 测试向量保留回归，避免 Game2D 依赖 Layout）；OQ-4 采纳 **4A**（Phase 4 不入库 `Box2D v3`，仅内置几何碰撞并预留未来可选扩展位）。
- 2026-12-10 · Claude（架构）：**RFC-0018 Accepted**（PR #134，精确输入时间戳与独立 Raw Input 通道，扩展 `RFC-0002`，`docs/rfc/0018-precise-input-timestamps.md`）：独立带 `size` 的 `LnvPlatformRawInputCaps`（不破坏 `LnvPlatformCaps` ABI）、无锁 SPSC 环（默认 2048、上限 16384、drop-newest 并上报 `dropped_since_last` 与 `sequence`）、强制关闭 `SDL_HINT_WINDOWS_RAW_KEYBOARD` 且保留传统键盘/IME 消息、Phase 4 仅定义 `LNV_RAW_INPUT_KEYBOARD`（OQ-3）；OQ-1 采纳非 Windows 平台降级为 `LNV_RAW_INPUT_TIME_PLATFORM_EVENT` 并如实上报精度；OQ-2 限定 `lnv_platform_raw_input_inject` 仅在 `host` 后端可用；补齐 Windows 独立线程前景降级方案（`T4-PLAT-04` 首步实测 `dwFlags = 0`，若收不到则注册 `RIDEV_INPUTSINK` 并在生产者按 `GetForegroundWindow()` 所属进程过滤、非本进程直接丢弃且不计入 `dropped_count`，显式 `LNV_RAW_INPUT_BACKGROUND` 不过滤）及失焦状态清理契约（生产者清零按住位图、Game2D 在 `LNV_EVENT_WINDOW_FOCUS_LOST` 释放全部动作，供 `RFC-0020` 引用）。
- 2026-12-10 · Claude（架构）：**RFC-0019 Accepted**（PR #135，Media 视频解码、GPU 同 API 零拷贝、`LnvMediaPlayer`、字幕与 `VideoView` 公共 API，扩展 `RFC-0013`，`docs/rfc/0019-media-video-player-and-subtitles.md`）：零新增 `modules.json` 模块依赖边（`LnvGpuYuvFrame` 置于 `gpu.h` 由 Media/Render2D/UI 共用，字幕解析归 Media、排版绘制归调用方 `VideoView`，Media 不依赖 Text/UI/Animation、UI 不依赖 Media）；四项 OQ 全采方案 A（`VideoView` 归 `LNV_WIDGETS_EXTENDED`、`LnvMediaVideoFrame` 不透明指针原子引用计数 + `LnvMediaSubtitleTrack` 不可变快照且保留 `0x68–0x6F`、`media_ui.h` 纯头文件内联助手、`render2d.h` 内置 `lnv_canvas_draw_yuv`）；D3D11 自建设备始终启用 `ID3D10Multithread::SetMultithreadProtected(TRUE)`，嵌入式宿主设备未启用时绝不代开而回退 CPU 上传并上报 `LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD`（仅针对 D3D11，`[media-worker]` 不做 RHI 调用，增加 D3D11 调试层 + ASan 1000 帧并发压测）；容器超 64 轨道仅记录前 64 条并在 `LnvMediaSourceInfo::tracks_truncated` 报告 `true`，越界选轨返回 `LNV_ERR_NOT_FOUND`。
- 2026-12-10 · Claude（架构）：**RFC-0020 Accepted、`specs/lnvpak-format.md` 转 `Normative` 并补记 `ADR-0017` §6**（PR #137，Game2D 核心模块公共 API、Core `lnv_crc32c` 与 `.lnvpak` 资源包规范，`docs/rfc/0020-game2d-and-lnvpak-api.md`）：OQ-1 采纳 **方案 A**（`tools/checks/modules.json` 为 `game2d` 新增可选依赖边 `"image"`，对称于 `text` 的 `"optional": ["image"]`，已补记入 `ADR-0017` §6）；OQ-2 采纳 **方案 B**（`LnvPak` 读取器 + `lnv_pak_as_file_system` 与 `LnvPakBuilder` 均归入 `Lunivect::Core` `include/lunivect/core/pak.h`，使纯 UI 应用也可挂载 `.lnvpak` 而无需链接 `Game2D`）；OQ-3 确认 `Game2D` 独占句柄标签段 `0x80–0x8F`（记入 `07-memory-and-lifetime.md` §1，`LnvPak` 为不透明指针不占标签）；OQ-4 采纳 **方案 A**（`LNV_HAS_AUDIO` 下提供 `LnvG2dSfxPool`）；条目 CRC 改为 `open_read` 不预读、顺序读取边读边校验并在 EOF 核对、`seek` 后停止校验并标记 `crc_verified = false`（仅用于损坏检测、非安全边界）；路径区分大小写不做 Unicode 规范化且打包器拒绝仅 ASCII 大小写冲突路径；`path_pool_offset` 严格等于 `toc_offset + entry_count * 48`。
- 2026-12-10 · 负责人决定（Claude 建议并记录）：**R-01 定案——在 Phase 4 之后插入 Phase 4S（1.0 稳定化）**。Phase 4（含 Opus 迁移收尾）完成后进入 Phase 4S：冻结 1.0 范围模块的 API/ABI，补齐文档与 SDK，做安全审计（不可信输入解析器的长时间 fuzz 与系统性审查），macOS 升为 Tier 1；1.0 在 Phase 4S 结束时发布，Phase 5 及以后顺延（版本号 1.1 起不变）。1.0 范围以 R-01（2026-12-01）为基线：Media 视频、3D、移动端完整适配为 1.x；进入 1.0 稳定范围的模块清单由 Phase 4S 任务书逐项确定（Neon 起草、Claude 审定）。Phase 4 期间接口仍为 `@stability experimental`，不提前冻结。理由：Opus 迁移是第一次端到端真实应用验证，之后冻结接口时机最好；Phase 5–7 不应建立在仍可变的接口上；多个不可信输入解析器需要在公开发布前集中加固；`SKILL.md` 的 AI 可用性依赖稳定接口。
- 2026-12-10 · Claude（架构）：**交接记录改为按 PR 独立文件，消除 `HANDOFF.md` 合并冲突**（同步修订 `AGENTS.md` §3 第 6 条）：各功能/文档 PR 不再修改 `HANDOFF.md`，改在 `docs/handoff/<YYYY-MM-DD>-<task-id>.md` 新建独立交接记录（新文件互不冲突）；`HANDOFF.md` 顶部的"当前状态"改在每轮结束时用一个单独的小 PR 汇总更新（如 `handoff: 2026-12-10 汇总`）；`TASKS.md` 照常改对应状态行。
- 2026-12-10 · Claude（架构）：**RFC-0013 小修订：`LnvMediaFeederStats` 改名为 `LnvMediaAudioFeederStats`**（源于 PR #122 / #129 AI 评测 T30 共性失误：`SKILL.md` 未列出类型名且原名与同组 `LnvMediaAudioFeeder` / `LnvMediaAudioFeederDesc` 前缀不一致；属 `@stability experimental`，同步更新 `include/lunivect/media.h`、`RFC-0013`、`SKILL.md` 与 `T30` 参考解）。
- 2026-12-10 · Claude（架构）：**RFC-0020 §7.0/§7.1 修订与 `LnvFileSystem` 追加可选 `seek` 回调**（解决 `T4-G2D-01` 实现前对照 `include/lunivect/core/fs.h` 发现的三处接口冲突）：（1）打包器不经只读 `LnvFileSystem` 写入，改为 `lnv_pak_builder_write_file(builder, native_path)` 与 `lnv_pak_builder_write_memory(builder, allocator, &out_data, &out_size)`；（2）采纳方案 B，在 `core/fs.h` 的 `LnvFileSystem` 末尾追加可选回调 `LnvResult (*seek)(void *user, LnvFile *file, uint64_t offset)`（1.0 前 Core 公共结构追加改动，不支持时为 `NULL`），原生文件系统、`LnvDirFileSystem` 与 `lnv_pak_as_file_system(pak)` 均实现 `seek`；pak 句柄一旦 `seek` 即停检 CRC 并置 `crc_verified = false`；pak 文件系统同时实现零拷贝 `map`（底层已映射或在内存时直接返回条目指针并校验全条目 CRC，除非设置了 `SKIP_ENTRY_CRC`；小资源走 `map`，大视频走 `seek` + `read`）；（3）`lnv_pak_open_fs`、`lnv_pak_as_file_system`、`lnv_g2d_assets_create` 统一采用 `const LnvFileSystem *`（`fs == NULL` 为原生文件系统），4 GiB 资源包统一经 `fs->seek` 访问，不对原生文件系统特殊处理。
