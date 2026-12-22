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
- 2026-12-13 · Claude（架构，按 R-01 定案授权）：**审定 1.0 稳定范围（`specs/1.0-stable-scope.md`，`T4S-SPEC-01`，PR #177）**，全部 41 份公共文件（896 处 `LNV_API`）定案为 **699 处 `stable`** 与 **197 处 `experimental`**，OQ-1–OQ-7 定案如下：（1）**OQ-1 Animation（方案 A）**：`RFC-0010` 基础动画（31 函数）升 `stable`，`RFC-0016` 时间线（`LnvStoryboard*`/`LnvTimeline*`，28 函数）标 `experimental`；（2）**OQ-2 基础 Audio（方案 B，拆分）**：设备枚举、输出流、四种播放模式、内容时钟、总线、EQ、限幅器、FFT tap（37 函数）升 `stable`，Signalsmith Stretch（`LNV_AUDIO_DSP_STRETCH` + `lnv_audio_dsp_set_stretch`）、波形峰值金字塔构建器/查询与 BPM 检测（9 函数）标 `experimental`，要求 `audio.h` 清晰分节且已核实 `stable` 结构体/函数零引用 `experimental` 类型；（3）**OQ-3 Media（方案 A）**：整份 `media.h`（66 函数）与 `media_ui.h` 标 `experimental`（音视频仍随 1.0 交付并由 CI 覆盖，不承诺 ABI）；（4）**OQ-4（方案 A）**：`core/pak.h`（14 函数）随 Core 升 `stable`，`game2d.h`（81 函数）与 `platform.h` 中 `RFC-0018` `lnv_platform_raw_input_*`（6 函数，单节标注）标 `experimental`；（5）**OQ-5（方案 A）**：`backend/gpu.h` SPI、`LnvGpuYuvFrame`/`LNV_YUV_*`、`lnv_gpu_texture_import_d3d11_plane`、`lnv_gpu_texture_import_vulkan_ahb_plane`、`lnv_canvas_draw_yuv` 与 `VideoView` 3 函数均标 `experimental`，且已核实 `stable` 结构体/函数零引用这些 `experimental` 类型；（6）**OQ-6（方案 A）**：6 个 GPU `LNV_ERR_NOT_IMPLEMENTED` 函数在 1.0 合法保留，不删 Phase 6 预留枚举值，在 `T4S-API-01` 同步改正文档注释与 `resources.c:356,911` 两处过时 `"Phase 2"` 报错文案；（7）**OQ-7（方案 A）**：实现与 `LC_NUMERIC` 无关的浮点解析（Windows `_create_locale`+`_strtod_l`、POSIX `newlocale`+`strtod_l`）与格式化（Windows `_snprintf_l`、POSIX `uselocale`+`snprintf`），替换全部 7 处调用，核实 Android API ≥ 26（`< 26` 留回退），并新增 `de_DE.UTF-8`/Windows 德语 locale 下解析 `opacity = 0.5` 与格式化输出的单测（CI 缺 locale 时显式注明原因跳过）。
- 2026-12-13 · Claude（架构）：**RFC-0021 Accepted**（PR #178，`T4S-RFC-01`，宿主接口表演进机制与 1.0 C ABI 兼容规则，关闭 `TD-004` 设计前置，`docs/rfc/0021-host-interface-evolution-and-abi.md`）：总体采纳**方案 A**，为 5 个缺失 `size` 的稳定宿主接口表（`LnvAllocator`、`LnvFileSystem`、`LnvJobExecutor`、`LnvLogSink`、`LnvPlatformHostServices`）统一新增首字段 `uint32_t size` 并沿用 `LNV_DESC_HAS`（`LnvAppCallbacks` 因按值嵌在 `LnvAppDesc` 中部定为固定布局）；**OQ-1（方案 A）**：1.0 前将 `LnvFileSystem::size` 回调改名为 `file_size` 并写入迁移文档；**OQ-2（方案 A）**：`MIN_SIZE_1_0` 定为 `1.0.0` 完整 `sizeof(T)` 并加 `_Static_assert`；**OQ-3 第 1 点（方案 A + 规则）**：旧库接受更大 `size` 并忽略尾部未知字段，但 §4.2 强制规定 1.x 追加的字段必须“被旧库忽略也安全”，否则必须配新函数或旧库会拒绝的标志位返回 `LNV_ERR_UNSUPPORTED`；**OQ-3 第 2 点（混合定案）**：`LnvGlyphRasterDesc` 在 1.0 前补上首字段 `uint32_t size`（方案 B），`LnvGpuRenderPassDesc`、`LnvGpuBindGroupDesc`、`LnvGpuCaps`、`LnvPlatformCaps` 保持固定布局（方案 A）；**OQ-4（方案 A）**：非 `LnvResult` 热路径遇非法 `size` 时 Debug `LNV_ASSERT`、Release 安全退化绝不越界，且在 `alloc.h` 写明 Release 下 `lnv_free` 会静默泄漏；确立 699 稳定符号、四类结构体、定宽枚举与 `LNV_DEPRECATED` 宏规则。
- 2026-12-13 · Claude（架构）：**ADR-0018 Accepted**（PR #180，`T4S-ADR-01`，1.0 C ABI 门禁工具、静态安装传递依赖 `KI-024` 与 SDK/合并发行版方案，`docs/adr/0018-abi-gate-sdk-and-amalgamation.md`）：**OQ-1（方案 A + 单一事实来源）**：`specs/abi-1.0.json` 签名基线直接派生自仓库已有、`metagen` 生成的 `schemas/api.schema.json`（只取 `@stability stable` 部分加枚举值，不另写 C 头文件解析器），`tools/checks/check_abi.py` 对比差异（删/改报错、追加放行）并配 4 项违规自测；结构体大小/对齐/偏移由三平台编译的 `tests/abi/test_abi_layout.c` `_Static_assert` 锁定；`tests/shared/check_exports.cmake` 补齐 Windows `.dll` 导出检查（`dumpbin /exports` 或 `llvm-readobj --coff-exports`）；不引入 `libabigail`；**OQ-2（方案 A + 冲突说明）**：静态 SDK 在 `lib/lunivect-deps/` 自带私有 `SDL3-static`、`ogg`、`opus`、`vorbis`、`dav1d`，补全 `LunivectConfig.cmake` 全部组件并在三平台 CI 增加构建树外静态+动态 `find_package(Lunivect)` 冒烟测试，文档与 `LunivectConfig.cmake` 注释写明应用自身链接 SDL3（或同名依赖）时请改用符号隐藏的 `Lunivect::Lunivect` 共享库；**OQ-3 第 1 点（方案 A）**：`amalgamate` `full` 配置档仅含 1.0 稳定集合（`ui` + `audio`），`media`/`game2d` 以模块库与共享库分发；**OQ-3 第 2 点（方案 A）**：1.0 SDK `bin/` 只放 `layoutc` 与 `lnvl-ls`，统一 `lunivect` CLI 留 Phase 5+。
- 2026-12-13 · Claude（架构）：**OQ-7 补充：locale 无关数值解析与格式化放入 Core 公共 API**（PR #182 审查定案，`include/lunivect/core/text.h`）：为避免跨模块重复维护四份平台 locale 代码，在 `Lunivect::Core` 新增两项 `@stability stable` 公共函数 `lnv_parse_f64(str, len, &out_value, &out_consumed)` 与 `lnv_format_f64(value, significant_digits, buf, cap, &out_len)`，全仓仅保留 `src/core/text.c` 一份实现（Windows `_create_locale`+`_strtod_l`/`_snprintf_s_l`、POSIX `newlocale`+`strtod_l`/`uselocale`、`Android < 26` 回退），Layout / LSP / Media / Rhythm / Player Demo 全部统一调用 Core；1.0 稳定集合 `LNV_API` 由 699 项增至 **701 项**（`core/text.h` +2）。
- 2026-12-14 · Claude（架构）：**`B-SIZE` 1.0 接受 `hello-quad.exe` = 4.24 MiB，发布回归上限设为 4.5 MiB**（PR #210，`T4S-PERF-01`，`specs/perf-thresholds-1.0.json`）：（1）MSVC Release 构建（`/O2 /Ob2`、不带 `/DEBUG`）已默认启用 `/Gy`（函数级链接）与 `/OPT:REF,ICF`，不再重复追加这些标志；（2）1.0 接受当前实测的 `4,443,136 B`（`4.24 MiB`），因为 `docs/performance/01-budget.md` §3 原估算合计即为 2.5–4.8 MB 且仅计单个 D3D11 后端，当前默认构建同时编入了 D3D11 + Vulkan 后端与 Windows UIA 无障碍桥接，4.24 MiB 仍在估算区间内；进一步压缩需 LTO（静态库发行不能带 LTO 位码）或裁剪 HarfBuzz/SDL3，风险与工作量不适合放在 1.0 冻结期；（3）将 `specs/perf-thresholds-1.0.json` 中 `B-SIZE.hello_quad_bytes` 的 `release_limit` 调整为 `4718592`（4.5 MiB）以拦住后续体积增长，3 MiB 继续保留为长期目标；（4）**1.x 跟进项**：在后续 PR 用链接器 `/MAP` 产出按模块（SDL3、FreeType、HarfBuzz、SheenBidi/libunibreak、Vulkan 后端、各 Lunivect 模块、内置着色器）的 `.text`/`.rdata` 体积分解并实测 `LNV_GPU_VULKAN=OFF` 的 D3D11-only `hello-quad.exe`，作为 1.x 裁剪依赖的前置实测数据。
- 2026-12-14 · 负责人决定（Claude 建议并记录）：**1.0 范围扩大——3D、D3D12、OpenGL ES 3 兼容后端与移动端进入 1.0，1.0 推迟到 Phase 5–7 完成后发布**。负责人希望第一版完成度高，选择"等 3D 一起发"，不按 Phase 4S 原范围先发。
  - （1）**范围**：1.0 = `specs/1.0-stable-scope.md` 的原范围，加上 Phase 5（专业控件、Binary Viewer）、Phase 6（GPU 扩展、D3D12 后端、Render3D、Scene3D、Viewport3D、Model Viewer）和 Phase 7（Android/iOS 完整适配、OpenGL ES 3.0 兼容后端、Windows ARM64、低端设备兼容性测试）。语言绑定、网页平台（WebGL 2 / WebGPU）与 Studio 仍在 1.0 之后。Phase 5/6/7 的版本号改为 0.5/0.6/0.7，最后由新增的 Phase R 发布 1.0（`ROADMAP.md`）。
  - （2）**D3D12**：由"Phase 6 再决定"改为确定实现，动工前先写 ADR。D3D11 仍是 Windows 上界面与嵌入宿主的默认后端，D3D12 用于 3D 与计算；两者如何选择由该 ADR 规定。
  - （3）**OpenGL ES 3.0 兼容后端**：取消"1.0 前不做 OpenGL"的非目标（`docs/architecture/01-product-positioning.md` §5）。新增 OpenGL ES 3.0 后端，与桌面 OpenGL 3.3 共用实现，用于两种情况：Android 上 Vulkan 驱动不可靠的设备，以及嵌入 OpenGL 宿主。动工前先写 ADR。这个后端缺少的功能通过能力查询报告，不能在公共 API 里假装支持。
  - （4）**体积**：任务书 §25 的"≤ 3 MB"不是负责人定的目标，取消。`B-SIZE` 保留为按构建配置的回归上限，只用来发现意外增长。有意新增功能时（例如把 D3D12 编入默认构建），在同一 PR 调整上限并写明原因。每个图形后端继续是编译开关。上一条（`B-SIZE` 接受 4.24 MiB）中"3 MiB 继续保留为长期目标"一句作废。
  - （5）**Phase 4S 的处理**：已完成的工作保留。现有模块的 ABI 门禁继续以 `specs/abi-1.0.json` 为基线运行。1.0 发布前仍可修改已冻结的接口，但每次修改都要有 RFC，并在同一 PR 更新基线。G-07 第二轮照常完成。`T4S-REL-01`、`T4S-SEC-02`、`T4S-BRAND-01`、`T4S-VAL-01` 移到 Phase R，等新模块完成后对全部范围执行，第三方审计与实机验收只做一次。
  - （6）**先做的事**：设计 GPU 扩展之前，Neon 先做 `T4S-GPU-01`，逐条审查现有 `gpu.h` 的语义能否在 D3D12 与 OpenGL ES 3.0 上实现。审查结论作为 GPU 扩展 RFC 和两份后端 ADR 的输入。之后由 Neon 写 Phase 5–7 任务书，Claude 审查。
- 2026-12-14 · 负责人决定（Claude 建议并记录）：**法律终审完成、版权人、名称保留、安全审查改用免费工具**。
  - （1）**法律终审**：负责人已阅读 `LICENSE`、`THIRD_PARTY_NOTICES.txt`、`TRADEMARK.md` 与 ADR-0008（视频编解码专利边界），没有异议。`T4S-LIC-01` 的法律终审项完成。
  - （2）**版权人**：`LICENSE` 与 SBOM（`tools/deps/deps.py`）中的版权人改为负责人的 GitHub 用户名 `cux-rn`，原为 "The Lunivect Authors"。仓库公开，不写真名。
  - （3）**名称保留**：负责人人工检索商标后，报告的最接近结果是 GitHub 项目 `lovach/Lunavect`（2026-09-12 创建，MIT 许可，macOS 菜单栏应用，约 50 星）。Claude 的建议是保留 "Lunivect"，理由有三：
    - 对方是终端用户应用，本项目是 C 语言 UI 框架，产品类别不同；
    - 两者都是开源项目，没有发现对方注册商标；
    - 改名牵涉品牌资产、CMake 包名、文档和仓库名，成本不小。

    负责人同意。以后注册商标或商业推广前要复查，重点看 `Lunavect` 是否申请了第 9 类或第 42 类商标（`assets/branding/BRAND.md` §9，`KI-001` 已解决）。
  - （4）**安全审查改用免费工具**：`T4S-SEC-02` 不再要求付费的第三方安全审计。Phase R 的安全门槛改为以下组合，高危问题清零仍是门槛：
    - G-07 长时 fuzz（覆盖全部 fuzz 目标，包括 Phase 5–7 新增的）；
    - CI 中的 ASan、UBSan、TSan；
    - GitHub CodeQL 代码扫描与 OpenSSF Scorecard，这两项公开仓库免费，由 Neon 接入，涉及工作流的部分由 Claude 手动合并；
    - `SECURITY.md` 的漏洞报告渠道；
    - Gemini 按模块反复审查，每个发现都要先写出能复现的失败测试才算成立。

    第三方审计改为 1.0 之后、有用户以后，再申请 OSS-Fuzz 或 OSTIF 等免费项目，它不再是发布门槛。原因是付费审计的费用对个人项目不现实。
- 2026-12-14 · Claude（架构）：**RFC-0022 Accepted**（PR #218，`T6-RFC-01`，GPU API 1.0 冻结前适配修订 B-01 至 B-10 与 Phase 6 3D/计算 RHI 扩展，`docs/rfc/0022-gpu-extensions-and-backend-fit.md`）：（1）落地 `T4S-GPU-01`（PR #216）全部 B-01–B-10 定案：新增 `@thread any-thread` `lnv_gpu_device_format_features`、设备首选交换链格式与 `lnv_gpu_swapchain_format`、移除 6 个公共 `*_COUNT` 宏（暂不预留 GLES 枚举）、多目标独立混合与 `base_vertex` 能力位、Render2D `ClipTable` ≤ 16 KiB 收敛、各向异性静默钳位与 `device_recover` 允许返回 `LNV_ERR_BUSY`、B-10 按着色器开关控制 DXC `-fvk-support-nonzero-base-*`（内置着色器一律关闭以确保无 `shaderDrawParameters` 的 Vulkan 设备正常绘制 UI，用户着色器默认开启，Render2D 断言 `first_vertex == 0 && base_vertex == 0`，Vulkan 无 `shaderDrawParameters` 时拒绝含 `OpCapability DrawParameters (4427)` 的 SPIR-V）；（2）**OQ-1（方案 B + 返回 `LnvResult`）**：`LnvGpuCaps` 改为以 `uint32_t size` 开头并定义冻结常量 `LNV_GPU_CAPS_SIZE_1_0`、删除冗余 `compute`/`storage_textures` 布尔字段统一至 `features`，`lnv_gpu_device_caps` 改为返回 `LnvResult`，遇 `size < LNV_GPU_CAPS_SIZE_1_0` 不写任何字节返回 `LNV_ERR_INVALID_ARGUMENT`，否则仅写前 `min(caller_size, sizeof(LnvGpuCaps))` 字节不触碰尾部并写回实际写入字节数；同步登记 `KI-073` 将 `src/platform/raw_input.c:113` 对齐至同规则；（3）**OQ-2（方案 A）**：`LnvGpuRenderPassDesc` 新增首字段 `uint32_t size` 与 `LNV_GPU_RENDER_PASS_DESC_SIZE_1_0`；（4）**OQ-3（方案 A）**：1.0 `LNV_GPU_BUFFER_STORAGE` 仅提供原始字节寻址缓冲，未来结构化缓冲须配新标志位；（5）**OQ-4（方案 A）**：新增 `lnv_gpu_cmd_copy_texture` 并写明 GLES 3.0 仅可渲染颜色走 `glBlitFramebuffer` 的降级契约；（6）规范深度/模板（按设备查询选型，不假定单一格式通用）、MSAA + Resolve、Cube/CubeArray、`2D_ARRAY` RT、计算管线/通道与间接绘制，并按 `DECISIONS.md` 2026-12-14 第（5）条随 `T6-GPU-01` 同步刷新 `specs/abi-1.0.json` 与 `tests/abi/test_abi_layout.c`。
- 2026-12-14 · Claude（架构）：`merge-on-green` 的打标签和推送触发用 `pull_request`，不用 `pull_request_target`（KI-118）。
    - 原因：GitHub 在公开仓库上拒绝 `pull_request_target`，作业根本不会运行（KI-036 已经遇到过一次）。
    - 16-ci.md 6.2 担心 `pull_request` 运行的是 PR 分支上的工作流文件，PR 可以改它来拿写权限。但只有同仓库的 PR 才拿得到写令牌，而能往本仓库推分支的人，本来就能用 `push` 触发的工作流拿到同样的写权限，所以这样不会多给任何人权限。fork 的 PR 只有只读令牌，作业也会把它们过滤掉。
    - 修改工作流文件的 PR 仍由审查者手动合并。
- 2026-12-15 · Claude（架构）：已知问题改为每条一个文件，`KNOWN_ISSUES.md` 改成定期生成的总表，各 PR 不再修改它。
    - 原因：每个登记或关闭 KI 的 PR 都改 `KNOWN_ISSUES.md` 表格的同一处，合进一个，其余的就和 main 冲突，只能逐个先同步 main、再等一整轮 CI。2026-12-14 那一批 PR 因此逐个合并，每个约 32 分钟。`HANDOFF.md` 已经按同样的原因改成每个任务一份交接文件（AGENTS.md §3.6），这里照同一个办法处理。
    - 唯一事实来源：`docs/known-issues/KI-<NNN>.md`，一条一个文件。内容保留现有五列：标题行 `# KI-<NNN>`，然后是"影响""状态""登记"三项，最后是描述正文。状态用词沿用现表（`open`、`已解决（日期，PR）`、`superseded by KI-<NNN>` 等），`tools/release/check_release.py` 的关闭/豁免判定规则不变。
    - `KNOWN_ISSUES.md` 由工具从这些文件生成，文件开头写明"生成的快照，以 `docs/known-issues/` 为准"。各 PR 只增改条目文件；总表在每轮的 `handoff: YYYY-MM-DD 汇总` PR 里重新生成。CI 不要求它与条目文件同步，只检查表里的每个编号都有对应的条目文件。
    - 工具：`tools/known_issues.py`，提供 `render`（生成 `KNOWN_ISSUES.md`）、`check`（格式、编号唯一、文件名与标题一致，接入 `check_repo.py`）、`list [--open]`（在终端列出）三个子命令，附单元测试。`check_release.py` 改为读条目文件。
    - 编号分段，避免两个 PR 新建同名文件：Neon 用 120–299，Claude 用 300–399，云端会话、GPT/Codex 等其他参与者从 400 起，由派活的人在任务说明里给出具体区间。万一撞号，后合并的 PR 改号。
    - 由 Neon 实现（一个 PR，包括迁移现有条目、工具、测试和 AGENTS.md/CONTRIBUTING.md 的说明）。迁移脚本按现表逐行生成文件，不改任何条目的文字；迁移 PR 合并后，仍在改 `KNOWN_ISSUES.md` 的 PR 由作者改成修改对应的条目文件。
- 2026-12-15 · Claude（架构）：**ADR-0020 Accepted**（PR #264，`T7-ADR-01`，OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用兼容后端与着色器策略，`docs/adr/0020-gles3-and-gl33-backend.md`）：OQ-1–OQ-4 均采用方案 A——（1）新增 `LNV_GPU_BACKEND_GLES3 = 5u`（覆盖 GLES 3.0+ 与桌面 GL 3.3 Core）；（2）新增 `LNV_GPU_SHADER_GLSL_ES3 = 6u` 与 `LNV_GPU_SHADER_GLSL_330 = 7u`，由 `tools/shaderc` 经 SPIRV-Cross 离线生成；（3）Android `AUTO` 模式在 `API < 29` 直接选 GLES 3.0、`API >= 29` 优先 Vulkan 并配保守驱动黑名单（显式请求 Vulkan 绕过黑名单）；（4）嵌入模式提供 `lnv_gpu_texture_import_gles3_fbo` 将宿主 FBO 包装为只写渲染目标纹理句柄，支持同进程多 `QOpenGLWidget`。
- 2026-12-15 · Claude（架构）：**ADR-0022 Accepted**（PR #263，`T6-ADR-02`，3D 模型导入依赖选型 `cgltf` v1.15 与轻量 OBJ，`docs/adr/0022-3d-model-import-cgltf-and-obj.md`）：OQ-1–OQ-3 均采用方案 A，并将导入模块统一更名为 **`Lunivect::Ext::ModelImport`**（目录 `src/ext/model_import/`、开关 `LNV_ENABLE_MODEL_IMPORT`、`modules.json` 键 `ext_model_import`、头文件 `include/lunivect/ext/model_import.h`，fuzz 目标保持 `fuzz_gltf`/`fuzz_obj`）；作为可选运行时库提供直接导入并强制全部硬上限与沙盒 FS；严格遵循 glTF 2.0 规范，遇不支持的 `extensionsRequired` 返回 `LNV_ERR_UNSUPPORTED`，外部文件默认禁读。
- 2026-12-15 · Claude（架构）：**RFC-0024 Accepted**（PR #265，`T6-RFC-02`，Render3D / Scene3D / ModelImport / Viewport3D 公共 API，`docs/rfc/0024-render3d-scene3d-and-viewport3d-api.md`）：OQ-1–OQ-4 均采用方案 A——（1）默认色调映射算子采用 `LNV_R3D_TONEMAP_NEUTRAL`（Khronos PBR Neutral，对齐 glTF Sample Viewer），`ACES`/`AGX` 可选；（2）`Lunivect::Ext::Viewport3D` 独立成 CMake 目标与 `modules.json` 节点，与 2D `Lunivect::Ext` 解耦；（3）保持已冻结 `LnvAnimValue` 不变，`Scene3D` 以专用 `LnvS3dClip` 支持 Slerp / `CUBICSPLINE` / 8 路变形权重并复用 `Animation` 时钟与缓动；（4）设备丢失后内部资源自动重建，大网格默认不留 CPU 副本，中小网格可选 `LNV_R3D_MESH_RETAIN_CPU_COPY`；补充 `LnvR3dCaps` 分路径粒子上限（`max_particles_gpu` / `max_particles_cpu`），超限返回 `LNV_ERR_LIMIT_EXCEEDED`；同步登记 Render3D `0x90–0x9F` 与 Scene3D `0xA0–0xAF` 句柄标签段。
- 2026-12-15 · Claude（架构）：**ADR-0021 Accepted**（PR #266，`T5-ADR-01`，Binary Viewer 反汇编库依赖选型 Capstone 5.0.9，`docs/adr/0021-binary-viewer-disassembler-capstone.md`）：OQ-1–OQ-3 均采用方案 A——（1）独立可选目标 `Lunivect::Ext::DisasmCapstone` 默认 `OFF`（构建 `apps/binary-viewer` 自动开启），`include/lunivect/ext/disasm_capstone.h` 公共 API 须在 `T5-EXT-02` 动工前补写进 `RFC-0023` §3；（2）默认保留 x86 AT&T 语法（`CAPSTONE_X86_ATT_DISABLE=OFF`），实测体积增量 > 150 KiB 再评估；（3）仅入库 Capstone `5.0.9`（提交 `02257584`）构建 x86 + AArch64 所需的最小源码子集并同时保留 `LICENSE.TXT`（BSD-3-Clause）与 `LICENSE_LLVM.TXT`（NCSA）；（4）分配器桥接使用 `LNV_THREAD_LOCAL`，当前线程未压入分配器时必须返回 `NULL`（Debug 断言），绝不退回 libc `malloc`。
- 2026-12-16 · Claude（架构）：**RFC-0024 §2.7 文字修订**（随 PR #284 跟进）：`include/lunivect/shaders/render3d_custom.hlsli` 预声明的两个自定义采样器为 `lnv_r3d_sampler`（`register(s0)`，对应 `lnv_r3d_tex0`）与 `lnv_r3d_sampler1`（`register(s1)`，对应 `lnv_r3d_tex1`），已在 `RFC-0024` §2.7 补全说明。
- 2026-12-15 · Claude（架构）：**RFC-0023 Accepted**（PR #221、#255，`T5-RFC-01` / `T5-RFC-01b`，Phase 5 专业控件公共 API、元数据与 Windows UIA 富文本补齐，`docs/rfc/0023-phase5-pro-widgets-and-uia-richtext.md`）：（1）**OQ-1（方案 A）**：新增 `include/lunivect/ui_pro.h` 承载 7 个内置专业控件（`TextArea`、`ComboBox`、`Toast`、`TreeView`、`TableView`、`PropertyGrid`、`DockSpace`）的 C API，`ui.h` 增补 `LNV_WIDGETS_PRO = 0x8u`、`LNV_ROLE_TEXT_AREA`..`LNV_ROLE_GRAPH`（26..36）、`LnvSemanticInfo`/`LnvWidgetCallbacks` 尾部扩展与 `lnv_ui_semantic_text_*`；（2）**OQ-2（方案 A）**：`Lunivect::Ext` 为统一可选库（`LNV_ENABLE_EXT`）配合单控件翻译单元裁剪；（3）**OQ-3**：`LnvByteSource` 默认按需读取（`seek` + `read` + 64 KiB LRU 页缓存），整文件映射需显式 `LNV_BYTE_SOURCE_ALLOW_MAP`；（4）**OQ-4（方案 A）**：扩展控件元数据置于 `metadata/ext/`；（5）**`Rev-OQ-1`（方案 A）**：`DockSpace` 浮动面板子树留在主 `LnvUi`，通过 §2.7.1 多视口机制支持次级原生窗口；全部新增 API 初始标 `@stability experimental`。
- 2026-12-16 · Claude（架构）：**RFC-0023 §8 增量修订 Accepted**（PR #289，`SpinBox`、只读 `RichText` 与内置 UI 文案覆写表）：`Rev2-OQ-1`（`LNV_ROLE_SPIN_BUTTON = 37u`）、`Rev2-OQ-2`（专用 `lnv_rich_text_set_link_callback`）、`Rev2-OQ-3`（忽略未知高版本 `LnvUiStringId`）均采用方案 A；`LnvRichTextSpan` 与 `LnvUiStringEntry` 为数组元素不带 `size`；`SpinBox` 以 `double` 为唯一真实值并对齐 `Slider` 的事件规则；`RichText` 链接虚拟子项 `sub_id` 为 1-based 链接序号且无链接时不作 Tab 停靠点；文案表去重已知 ID 并含 `LNV_UI_STR_SPIN_INCREMENT`/`LNV_UI_STR_SPIN_DECREMENT`。
- 2026-12-16 · Claude（架构）：**RFC-0023 §8.2 文字修订**（随 PR #293 跟进）：`base.h` 不存在 `LNV_ERR_BUFFER_TOO_SMALL`，`lnv_rich_text_get_plain_text` 缓冲区不足时按 `core/text.h:171` 既有约定返回 `LNV_ERR_LIMIT_EXCEEDED` 并向 `*out_len` 写入所需字节数（不含 NUL）。
- 2026-12-16 · Claude（架构）：**RFC-0023 Revision 3 Accepted**（PR #301，`TreeView`、`TableView`、`PropertyGrid` 公共 API 补全）：补齐 §2.4–§2.6 全部控件函数、类型（`LnvTreeViewDelegate`、`LnvTableSortRequestArgs`、`LnvTableSortCmpFn`、`LnvTableSortDoneFn`）、常量（`LNV_TREE_CHANGE_*`、`LNV_TABLE_MAX_COLUMNS = 256u`、`LNV_TABLE_MAX_TITLE_BYTES = 1024u`、`LNV_PROPERTY_GRID_MAX_ENTRIES = 4096u`）与元数据属性/事件；**`Rev3-OQ-1` 采用方案 A**——`lnv_table_sort_index_async` 增加 `const LnvAllocator *allocator` 参数（`NULL` 回退 `lnv_default_allocator()`），任务上下文在工作线程上释放，`allocator` 必须能跨线程安全使用。
- 2026-12-19 · GPT/Codex（临时接替审查与架构定案）：**RFC-0023 Revision 4 Accepted**（PR #303，`DockSpace` 完整公共 API 与契约补齐，`docs/rfc/0023-phase5-pro-widgets-and-uia-richtext.md`）：补齐 `LNV_DOCK_MAX_*` 上限、`DockSpace.json` 属性与事件、`LnvDockEventArgs`（`panel_id` 仅在回调同步返回前有效）、全部控件 API 的 `@thread`/`@ownership`/`@return` 契约；明确关闭按钮仅发 `onPanelClose` 请求并由应用显式调用 `remove_panel`、回调重入安全与延迟销毁、自锚定按 UTF-8 字节内容比较、`split_ratio` 非有限拒绝与 `[0.05, 0.95]` 夹紧、`NULL` 锚点指向默认中心组/空树建首组/未知非空 ID 返回 `NOT_FOUND`/成功深度复制 ID 与标题且失败不接管 `content`、键盘等价路径 `Ctrl+Tab`/`Ctrl+Shift+Tab`（不使用 `LNV_MOD_PRIMARY`）及 `LNV_ROLE_TAB_LIST`/`TAB`/`SPLITTER` 无障碍映射。
- 2026-12-19 · GPT/Codex（临时接替审查与架构定案）：**RFC-0027 Accepted**（PR #304，`T7-GPU-01`，`include/lunivect/gpu_gles3.h` GLES 3.0 / 桌面 OpenGL 3.3 嵌入公共 API，`docs/rfc/0027-gpu-gles3-api.md`）：零系统 GL 头文件依赖（`uint32_t` 对象名），初始标 `@stability experimental`；补齐 `gpu.h` 增量枚举值 `LNV_GPU_BACKEND_GLES3 = 5u`、`LNV_GPU_SHADER_GLSL_ES3 = 6u`、`LNV_GPU_SHADER_GLSL_330 = 7u` 及独立窗口创建路径；统一活跃/丢失/恢复三阶段上下文与导入对象借用契约（`lost` 与丢失期间销毁零 GL 调用、`restore` 仅对新 current 上下文调 GL 且失败清理回落 lost 允许重试）；导入 FBO 为只写颜色目标（混搭深度附件返回 `LNV_ERR_UNSUPPORTED`），`sample_count` 对齐 `gpu.h`（0/1 为非 MSAA，仅接受 2/4/8 且超设备上限返回 `UNSUPPORTED`），纹理与 FBO 元数据由宿主保证并在 Debug 活跃期经 `glGetError()` 检查（排空宿主遗留错误，丢失清理期禁调）。
- 2026-12-19 · 负责人决定（OQ-1）与 GPT/Codex 架构审定（OQ-2–OQ-4，PR #308，`T5-RFC-02` / `RFC-0026` 开放问题定案）：**负责人直接裁定 macOS 原生全局菜单栏（`NSMenu`）纳入 1.0（`OQ-1 = B`）；GPT/Codex（临时接替架构审查）审定 `OQ-2`/`OQ-3`/`OQ-4` 均采用方案 A**。
  - **OQ-1（选 B，负责人裁定）**：在 1.0 `T5-PLAT-01` 中交付声明式原生全局应用菜单 API（`lnv_platform_set_app_menu` / `lnv_platform_app_menu_epoch` / `lnv_platform_app_menu_set_item_state`、`LNV_EVENT_APP_MENU_ACTIVATED`、`LnvPlatformCapsEx::app_menu`），在 macOS 上映射原生 `NSMenu`，非 macOS 诚实降级返回 `LNV_ERR_UNSUPPORTED`；macOS CI 自动化测试与真机交互验收在实现 PR 与文档中严格分开如实标注。
  - **OQ-2（选 A，GPT/Codex 架构审定）**：`Lunivect::Platform` 不新增 `image` 依赖边，仅提供完整 BMP（`image/bmp`）RGBA8 便捷函数（配 `fuzz_clipboard_bmp`），PNG 读写走通用 MIME + `Lunivect::Image`。
  - **OQ-3（选 A，GPT/Codex 架构审定）**：1.0 多格式剪贴板与对外拖放统一采用发起时有界深拷贝快照（上限 64 MiB），不暴露外部延迟提供回调。
  - **OQ-4（选 A，GPT/Codex 架构审定）**：1.0 `T5-DEV-01`（`Lunivect::Inspect`）仅交付进程内 C API、调试叠加层、JSON 快照与 Lint（Release 默认编译排除，密码字段全路径脱敏），本地 IPC 随 1.x CLI 交付。
  - 注：`RFC-0026` 整份转 `Accepted` 待 §7 `NSMenu` 契约复审通过后再行登记。
- 2026-12-19 · GPT/Codex（代理架构审查）：**RFC-0026 Accepted**（PR #308，`T5-RFC-02`，桌面平台集成补齐与运行时检查器 `Lunivect::Inspect` 公共 API，`docs/rfc/0026-desktop-integration-and-inspect.md`）：终审通过（`OQ-1 = B` 由负责人裁定 macOS 原生全局 `NSMenu` 纳入 1.0，`OQ-2/3/4 = A` 由 GPT/Codex 架构审定），整份 `RFC-0026` 定案为 `Accepted`。随定案补充两处精确契约：（1）统一使用既有 `lnv_platform_poll_event` / `lnv_platform_wait_event`（`include/lunivect/platform.h:127,133`）与 `lnv_app_poll`（`include/lunivect/app.h:123`）驱动内部事件泵，不新增 `lnv_platform_pump` 公共符号；（2）`LnvApp` 默认菜单编辑命令路由除核对 `target_window_id` 外，还须按内部焦点/编辑目标单调版本校验，同一窗口内文档或编辑焦点由 A 切至 B 时丢弃旧剪切/粘贴等滞留编辑动作（在 `T5-PLAT-01` 实现 PR 中补齐同窗口 A→B 回归测试）。
- 2026-12-20 · Claude（架构）：**RFC-0023 §2.7 勘误——DockSpace 浮动位置 `x`/`y` 统一为 `RFC-0026` 虚拟桌面坐标，`w`/`h` 保持 DIP**（PR #318，`KI-403`）：避免混合 DPI 下“桌面坐标 ÷ 所在屏比例”不可逆导致跨屏还原漂移。布局 JSON `x`/`y`、`lnv_dock_space_float_panel` 与 `LnvUiHostServices::create_floating_window` 的 `x`/`y` 统一为 `RFC-0026` §2.2 虚拟桌面坐标（可为负），`w`/`h` 仍为 DIP；参数名 `placement_hint_dip` 改名为 `placement_hint`（不影响 ABI）；`LnvApp` 直接经 `get_position`/`set_position` 读写，移动后若 `content_scale` 变化按 DIP 重设尺寸，屏外或移除屏幕的坐标拉回最近屏的 `usable_*` 区域保证标题栏可点；仅由 `LnvApp` 上报位置，次级视口不再读取携带 DIP 坐标的 `LNV_EVENT_WINDOW_MOVED`，`host` 嵌入与 Wayland 保留最后一次提示值；JSON `version` 保持 1。
- 2026-12-20 · Claude（架构）：**RFC-0026 §3 剪贴板平台实现与纯文本契约勘误**（PR #319，关闭 `KI-404`，登记 `KI-185`）：（1）`lnv_platform_destroy` 绝不清空系统剪贴板（SDL3 路径依赖 `SDL_VideoQuit` 内部的 `SDL_CancelClipboardData(0)` 单次清理快照而不触碰系统剪贴板）；（2）Windows（`src/platform/clipboard_win32.c`，不依赖 SDL）与 macOS（`src/platform/clipboard_cocoa.m`，`NSPasteboardItem setData:forType:`）的写入改为原生立即写入，彻底消除 Cocoa 惰性提供者悬空、Cocoa 单项文本特例误读与 Win32 自定义 MIME 假成功，并保证平台销毁与进程退出后内容仍可粘贴；Windows 0 字节与精确长度由私有格式 `Lunivect.ClipboardLengths.v1` 维护，`text/html` ↔ Win32 `HTML Format` 转换放后续 PR（`KI-185`）；Linux（X11/Wayland）继续走 SDL3 并在头文件注明退出后持久性取决于桌面剪贴板管理器；（3）`text/plain`（带或不带 `charset=utf-8`）含 NUL 或非法 UTF-8 时在 `platform.c` 调用任何后端之前统一返回 `LNV_ERR_INVALID_DATA`，其他 MIME 允许原始字节与 NUL；（4）`host_cb_depth` 推广至覆盖全部 `LnvPlatformHostServices` 回调，拦截回调内重入 `lnv_platform_destroy`（`LNV_ERR_PRECONDITION`）；（5）Windows 剪贴板测试隔离至私有窗口站与跨进程原生接收端，macOS/Linux 剪贴板测试仅在 `CI` 环境变量存在时运行，避免改写开发者真实剪贴板。
- 2026-12-20 · Claude（架构）：**RFC-0026 §7 勘误定案**（PR #321，macOS 原生全局菜单栏补充 4 个标准角色，`docs/rfc/0026-desktop-integration-and-inspect.md`）：在 `LnvAppMenuRole` 末尾增补 `LNV_APP_MENU_ROLE_SERVICES`（16，应用菜单内“服务”子菜单，登记至 `NSApp.servicesMenu`）、`LNV_APP_MENU_ROLE_WINDOW_MENU`（17，登记至 `NSApp.windowsMenu`，系统自动列出打开窗口）、`LNV_APP_MENU_ROLE_HELP_MENU`（18，登记至 `NSApp.helpMenu`，自带系统菜单搜索）与 `LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN`（19，仅 `ACTION` 项，OS 直连 `toggleFullScreen:`）。前三个角色仅允许用在 `LNV_APP_MENU_ITEM_SUBMENU` 项上且全树各最多 1 个（类型不符或重复均返回 `LNV_ERR_INVALID_ARGUMENT` 且原子保留旧菜单）；允许 `item_id == 0u`，替换或销毁平台时同步重置 `NSApp` 引用避免悬空。
- 2026-12-20 · Claude（架构）：**RFC-0028 Accepted**（PR #321，`T5-RFC-03`，桌面工作台基础设施公共 API，`docs/rfc/0028-desktop-workbench-infrastructure.md`）：四个开放问题定案（**OQ-1 = A**：`LnvUndoStack`/`LnvSettings` 归 Core、其余归 UI、`lnv_app_set_menu_model` 归 App，零新增依赖边；**OQ-2 = A（不插节点）**：Windows/Linux 仅绑定布局中已有 `MenuBar`，无则不显示并记一次警告，macOS 自动转 `NSMenu` 并默认隐藏 `MenuBar`；**OQ-3 = A**：UI 线程提交 + 跨线程引用计数取消令牌 `LnvPaletteQuery *`；**OQ-4 = A**：`TabView` 默认 `LINEAR`、`DockSpace` 默认 `MRU` 配切换弹层）。同步定案关键契约：菜单/命令面板/工具栏按打开或进入前的 `previous_focus` 解析作用域且鼠标点工具栏不夺焦；`LnvCommandDesc` 尾增 `shortcut_second`、1.0 去 `when_context`（以 `scope` 判重叠）、每命令最多 4 键位、未注册命令覆盖保留不丢、键位哈希索引与第二段消费丢弃后续 `TEXT_INPUT`；AltGr 保护（配波兰/德语测试）；跨平台统一 `role` 与 macOS 自动应用菜单归位及 Win/Linux 编辑角色优先文本控件；新增 `lnv_ui_icon_register`（矢量/位图）纳入 PR 1；`LnvUndoStack` 失败归调用方、分组失败逆向恢复失败则清空标脏、按整组淘汰、`TextField`/`TextArea` 1.0 仅 `LOCAL` 且空栈仍消费 `Ctrl+Z`；`LnvSettings` 高版本 `version > 1` 不改名只读、高 `schema_version` 保留未知键且不降版本、`double` 写小数点且 `get_f64` 接受整数、多开增量合并与符号链接/权限保留；`StatusBar` 默认关闭播报按分区开启；`CommandPalette` 同时匹配显示文字/命令名/分类；数组元素结构体补 `flags`/`reserved0`/`reserved1` 且 `lnv_menu_model_destroy` 自动解绑。实现分 6 个 PR（`T5-WB-01`–`T5-WB-06`），动态插件与脚本留 1.1。
- 2026-12-20 · 负责人决定（Claude 记录）：**1.0 高完成度推进与并发审查工作流调整**（同步更新 `AGENTS.md` §3 第 7 条）：（1）1.0 保持高完成度，Android 完整适配包含在内，不推迟；（2）实现代码由 Neon 完成，Claude 专注架构定案、审查与合并；（3）等待审查的 PR 上限由 3 个提高至 **6 个**，开发与审查并行，每开始新项前先用 `gh pr view <N> --comments` 核对未合并 PR 的最新意见，已通过分支不再推送；（4）允许使用子代理配合独立 `.worktrees/` 工作树（写入 `.git/info/exclude`）并行推进互不重叠的任务，提交前由主开发者通读核验。
- 2026-12-20 · Claude（架构）：**RFC-0025 Accepted**（PR #324，`T7-RFC-01`，移动端平台层 Android/iOS、多点触控手势与非 Windows 无障碍 API，`docs/rfc/0025-mobile-platform-gestures-and-a11y.md`）：四个开放问题定案（**OQ-1 = A + 三项增补**：独立 `LnvPlatformFile` 增补 `display_name`/`persist_uri`、1.0 移动端 `FOLDER` 返回 `UNSUPPORTED`、保存模式必截断 `"wt"`；**OQ-2 = A + 手势开始锁定归属**：有覆盖层时整次返回手势归 UI，无覆盖层归应用且未消费调 `moveTaskToBack` 不销毁 Activity；**OQ-3 = A + 边距离三步规则**：可见边框直接命中优先、否则外扩 48×48 dp 按到边最短距离胜出、受祖先裁剪与模态隔离；**OQ-4 = A**：`XCFramework` 含 `ios-arm64` 与 `ios-arm64_x86_64-simulator` 双片）。同步固化关键契约：Android 双线程分离（`lnv_android_main`、`GameActivity_onCreate`、`onNativeWindowDestroyed` 必等交换链释放、`onStop` 最长等 2 s、Lunivect 线程绝不同步等 Java 主线程）、iOS `lnv_ios_main`（主线程即 owner、`lnv_app_run` 返回 `UNSUPPORTED`）、TalkBack 极小互斥锁保护不可变语义快照指针交换与引用计数增持；`Pause != Background`、`SURFACE_DESTROYED` 无表面期复用 `LNV_ERR_BUSY`（零新增错误码、零 `sizeof(LnvEvent)` 变动）；软键盘 4 KiB 字素簇镜像协议（平台立即更新本地镜像、同 `revision` 连打不递增不回发、仅分歧时递增重同步、无组合且空闲 500 ms 才重滑窗、密码按 Unicode 码点 1:1 占位符脱敏）；触摸选词拖柄与浮动工具栏、5 条触摸拖拽归属与嵌套滚动规则、UI 手势事件 `LNV_UI_EVENT_PINCH`/`ROTATE`/`SWIPE`；安全区默认自动内缩与唯一 `lnv_ui_set_safe_insets`、`DockSpace` 移动端往返保留 `"floating"` 记录；音频焦点/路由事件（`Audio` 不依赖 `Platform`）与系统字体缩放；Android 1.0 支持图片剪贴板（读走 `ContentResolver`、写由 AAR 内置 `${applicationId}` `ContentProvider` 自动合并）、`window_show`/`window_restore` 空操作返回 `LNV_OK` 且忽略 `LnvWindowDesc` 桌面专属字段、`AndroidManifest.xml` 完整 `configChanges`（含 `locale`/`layoutDirection` 派发 `LNV_EVENT_LOCALE_CHANGED`）、AAR 与 16 KB 门禁覆盖 `arm64-v8a` + `x86_64`（不含 `armeabi-v7a`）、iPhone 120 Hz `CADisableMinimumFrameDurationOnPhone`。
- 2026-12-21 · Claude（架构）：**RFC-0023 Revision 5 勘误与 `KI-247` 定案**（重开 `T5-UI-05` / `T5-UI-06` 补完）：（1）在 `RFC-0023` §11 新增 `@stability experimental` 接口：`LNV_UI_EVENT_TOAST_ACTION = 270u`、`LNV_UI_EVENT_COLUMN_STATE_CHANGE = 271u`、`LnvToastEventArgs`（`Toast` `CLOSE` 亦携带，原因 0 超时 / 1 用户关闭 / 2 操作按钮 / 3 API / 4 被挤出，点操作按钮先发 `TOAST_ACTION` 再以原因 2 关闭）、`LnvTableColumnState` 与 `lnv_table_view_get_column_states` / `lnv_table_view_set_column_states`（忽略未知列、缺省列按原序跟后、失败不改现状），并规定列头拖动换位/右键显隐与键盘 `Alt+左右`/`Shift+左右`/`Space`、`TextArea` 的 `LNV_PROP_TEXT` 读取时按需同步至 16 MiB；（2）**`KI-247` 定案**：`STORAGE_TEXTURE` / `STORAGE_TEXTURE_ARRAY` 未带 `STORAGE_TEXTURES_WRITE_ONLY` 标志的检查前移至 `lnv_gpu_shader_create`（保留 `compute_pipeline_create` 检查），同步更新 `gpu.h` 两处注释并将 `common` 加入 `_lnv_gpu_suites`（随 PR J 落地）。
- 2026-12-21 · Claude（架构）：**`TextArea` `LNV_PROP_TEXT` 同步与 `VALUE_CHANGED` 定案**（PR `#335` 审查）：（1）文档在上次写属性之后改过时，`TextArea` 的 `LNV_PROP_TEXT` 写入跳过相等快速路径，总是应用；（2）该属性存在 `LNV_BINDING_TWO_WAY` 绑定或节点订阅了 `LNV_UI_EVENT_PROPERTY_CHANGED` 时，每次编辑立即生成快照并写回属性以触发与 `TextField` 相同的通知路径（无绑定且无订阅的控件不付此代价；超过 16 MiB 时不写回且每控件仅记一次警告日志）；（3）编辑后先派发 `LNV_UI_EVENT_VALUE_CHANGED` 再派发 `LNV_UI_EVENT_CHANGE`（与 `TextField` 顺序一致），`property` 填 `LNV_PROP_TEXT`，`old_value`/`new_value` 置为 `LNV_VALUE_NONE`，由接收方按需调 `lnv_node_get` 读取避免逐键复制整篇。
- 2026-12-21 · Claude（架构）：**KI-247 定案——`STORAGE_TEXTURE[_ARRAY]` 写只读标志校验前置至 `lnv_gpu_shader_create`**（PR J）：声明 `LNV_GPU_BINDING_STORAGE_TEXTURE` 或 `LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY` 且未设置 `LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY` 的着色器，在 `lnv_gpu_shader_create` 即返回 `LNV_ERR_UNSUPPORTED`（`lnv_gpu_compute_pipeline_create` 保留同一校验作为双重防线）；同步更新 `include/lunivect/gpu.h` 两处注释，保持 `tests/gpu/test_gpu.c:3226` 现有断言不变，并将 `common` 纳入 `tests/CMakeLists.txt` 的 `_lnv_gpu_suites` 以在 CI 执行 `gpu.common.*`。
- 2026-12-21 · Claude（架构）：**可输入/可筛选 `ComboBox` 定案**（随 PR `#338` 审查记录，`RFC-0023` §2.2 / §11，`@stability experimental`）：（1）`filterable` 临时筛选，结果必为列表项，提交/`Esc`/失焦清空筛选并恢复显示选中项；（2）`editable` 新增可双向绑定 `text`（`String`，仅 `editable` 时生效），选一项同步 `text`，输入完全匹配某项时 `selectedIndex` 指向它否则 `-1`，`Enter`/`Tab`/失焦提交并派发 `onChange`，两开关可同时打开；（3）两种模式内部挂载 `TextField` 子节点复用光标/选区/剪贴板/IME/撤销，焦点落在该子节点、下拉导航键由 `ComboBox` 在 tunnel 阶段先行拦截，之前“焦点留在 `ComboBox` 上”仅适用于只读模式；（4）打字自动展开，展开期间方向键和打字只移高亮不改选中项（`Enter`/`Tab`/点击提交，`Esc` 放弃），收起时方向键直接改选中项；（5）只读模式用 `KEY_DOWN` 做前缀跳转，不请求系统文字输入；完成前保持 `KI-281` 未关闭。
- 2026-12-21 · Claude（架构，由 Neon 随 `T5-PLAT-01` Part 4a 同步登记）：**RFC-0026 §6.1 RTL 脚本集合扩展至 37 个**（依第 024 轮第 4 项定案）：`lnv_locale_text_direction` 采用 Unicode 16.0 中字母双向类别为 `R` 或 `AL` 的全部文字，外加 `Aran`，在原 22 个脚本基础上增补 15 个（`Aran`、`Cprt`、`Gara`、`Mani`、`Merc`、`Mero`、`Narb`、`Nbat`、`Ougr`、`Palm`、`Phli`、`Phlp`、`Prti`、`Sarb`、`Sogo`）；同步固化 `LNV_LOCALE_MAX_TAGS = 64u`、`LNV_LOCALE_MAX_BYTES = 4096u`、`LNV_LOCALE_TAG_MAX_LEN = 256u`（严格小于 256 字节，无堆分配、不读取全局 locale），并配 `fuzz_locale_tag`。
- 2026-12-21 · Claude（架构）：**KI 编号区间调整**。Neon 的 120–299 已经用到 298，PR #355 因此把一个新问题写进了已有的 KI-187，覆盖了原来的 ModelImport 记录。
    - Neon 用完 299 后从 1000 起编号（1000–1999）；其他参与者的区间由"400 起"收窄为 400–999；Claude 仍用 300–399。`tools/known_issues.py` 已支持四位编号，不用改。
    - 已有编号的 KI 不得改写成别的问题。问题关闭后，记录本身保留；新问题一律新建编号。
- 2026-12-21 · Claude（架构）：**Android AGDK 回调表与自定义入口接口定案**（PR `#366`，`RFC-0025` §3.1.1 / §10.1，`@stability experimental`）：（1）接受 `LnvAndroidAgdkOps`、`lnv_platform_android_entry_start` 与 `lnv_platform_android_attach_activity_ex`——`liblunivect.so` 为预编译共享库，而 AGDK 原生实现须随导出 `GameActivity_onCreate` 的应用库链接，因此经回调表桥接；（2）`ops` 为 `NULL`、`ops->size < sizeof(LnvAndroidAgdkOps)`（v1 下限）或任一必需回调为 `NULL` 一律返回 `LNV_ERR_INVALID_ARGUMENT`，未来追加尾部字段按 `size` 判断；（3）`lnv_platform_android_attach_activity` 等价于 `attach_activity_ex(..., NULL)`，无回调表时软键盘、insets 与 IME 镜像返回 `LNV_ERR_UNSUPPORTED`；（4）静态库 `lunivect_android_entry` 始终构建并导出非 `LNV_API` 的 `lnv_android_entry_default_agdk_ops()`（不在 `liblunivect.so` 中），`LNV_ANDROID_DEFAULT_ENTRY=OFF` 仅隐藏 `GameActivity_onCreate`；（5）Prefab AAR 消费方必须使用 **`ANDROID_STL=c++_static`**（1.0 不支持 `c++_shared` 消费方）。
- 2026-12-21 · Claude（架构）：**RFC-0023 Revision 6 Accepted**（PR #370，`T5-EXT-01` 第一批扩展控件精确公共 API，`docs/rfc/0023-phase5-pro-widgets-and-uia-richtext.md` §12，全部新增符号 `@stability experimental`）：（1）**`Timeline` 更名为 `TimelineView`**（`include/lunivect/ext/timeline_view.h`、`LnvTimelineView*`、`lnv_timeline_view_*`），避免与 `include/lunivect/animation.h:620` 既有的 `LnvTimeline` / `lnv_timeline_*` 冲突；（2）**`Rev6-OQ-1` 采用方案 A（`LnvResult` 输出参数签名）**：在 `include/lunivect/ui.h` 新增 `lnv_node_widget_state(LnvUi *ui, LnvNode node, LnvWidgetClassId expected_class, void **out_state)`，失败置 `*out_state = NULL`，因 `src/ui/ui_registry.c:704-705` 子类替换而非扩展父类 `state_size`/`state_align`，仅做精确类 ID 匹配，返回指针仅在本次同步调用期间有效；（3）**`Rev6-OQ-2` 采用方案 A**：`src/ext/` 内独立实现 `CodeEditor` 编辑核（piece table 或 rope + 亚线性行起点索引、保留 LF/CRLF、`Text` 公开字素簇 API、状态收敛着色缓存、100 万行打开 `<= 1,000 ms` 与中间单字增删 `<= 1 ms` 性能预算、滚动仅着色可见行 ±32 行），不扩大 `ui_pro.h`；（4）**`Rev6-OQ-3` 采用方案 A**：扩展事件经既有 `lnv_ui_register_event` 动态注册（ID `>= 0x10000`）并按 `lnv_ui_find_event` 查找（`layout_runtime.c:1312` 已直接支持，实现 PR 须补 `.lnvl` 按名绑定集成测试）；（5）**`CodeEditor` 补齐 9 项 1.0 API**：按范围读写与行读取、带范围 `onCodeChange` 与单调 `version`、单选区、16 层装饰（编辑自动平移）、行号槽标记与 `onGutterClick`、纯文本查找与单次可撤销 `replace_all`、`LnvUndoStack` 归属（默认自带可借用宿主栈，空栈仍消费撤销重做，只读返回 `LNV_ERR_PRECONDITION`）、复用 `lnv_widget_set_text_input_ex` 镜像协议、`fuzz_code_editor`；（6）**推迟到 1.x**：多光标编辑与正则表达式查找。
- 2026-12-21 · 负责人决定（Claude 记录）：**轻量与性能是 Lunivect 的立身之本；体积按需。** 负责人原话："不要臃肿，性能要高，轻量，不然别人没有选择我们的理由，关于体积希望是按需的。"这一条修订 2026-12-14"取消 3 MB 体积目标"：仍不设总体积上限，但：(1) 不用的功能零代价——每项能力是可单独开关和链接的模块，领域功能（效果库、Lottie、SVG、代码编辑器、音频插件宿主、视频等）是可选的 `Ext` 模块，未使用的模块不进二进制；(2) 子系统、着色器、管线第一次用到时才初始化或创建，管线进持久缓存；(3) CI 对几个参考配置（最小窗口程序、典型 UI 应用、全功能）逐 PR 统计体积并按模块归因，对启动时间、内存、空闲 CPU/GPU、帧时间做回归检查，超过阈值必须在 PR 里说明；(4) 新增依赖或模块的 ADR 必须给出体积与性能代价。同时负责人确认：1.0 发布不急，先把地基做对；目标是让开发者（包括 AI）能用 Lunivect 重写各类软件（剪辑、编曲、办公、位图与矢量设计、代码编辑、系统工具等），各类都要支持，领域模块按"被多少类软件需要"排序，不按单一类别。
- 2026-12-21 · Claude（架构）：**RFC-0029 Accepted（范围与架构）**（PR #378，`T6-RFC-03`，视觉效果、材质与动效，`docs/rfc/0029-visual-effects-materials-and-motion.md`）：（1）**§1.2 按需与零代价**：效果/辉光/预设/粒子/窗口材质/动图/`Ext::Lottie` 按独立开关裁剪，未使用效果时零额外通道、零着色器编译、零中间纹理分配，且无背景滤镜和读目标混合模式的帧 GPU 命令流须与改动前一致；（2）**§1.3 精确 C API 分批定稿**：每个 `T6-FX-*` 任务的首个 PR 须为纯文档 PR（补齐完整声明、`*_default()`、`@thread`/`@ownership`/`@return`、错误码与硬上限），获批后再实现；（3）**§11 开放问题定案**：OQ-1=A（零回归证明）；OQ-2=初值+多玻璃融合进 1.0；OQ-3=A（透明交换链权威定义移至 `RFC-0030`）；OQ-4=A（参数化圆角多边形变形进 1.0 排效果最后）；OQ-5（另开 1.0 色彩管理 `T6-RFC-04`，Rive/任意 SVG 变形 1.x，散景/景深 1.0 低优，动画状态机 1.0）；OQ-6（另开 1.0 渲染线程 `T6-RFC-05` 原型先行、覆盖帧率减半风险，可视化效果编辑器 1.x）；OQ-7=全 A（动图归 `Image`、路径运算归 `Core`、吸顶归 `UI`）；OQ-8（`T6-FX-01`–`T6-FX-12` 分阶段推进）。
- 2026-12-21 · Claude（架构，按负责人原则）：**Qt 6 与参考应用缺口定案**（PR #379，`docs/status/parity/qt6.md`、`docs/status/parity/reference-apps.md`）：核心只放应用自己做不了的底层能力，领域功能一律做成可选 `Ext` 模块或构建开关（关掉不进二进制）；同档按“被多少类软件需要”排序、Opus 阻塞优先；新公共 API 先 RFC、新依赖先 ADR。（1）**进核心（1.0）**：`Core` 目录枚举/元信息与 `Platform` 文件监听、公开 JSON API、URL（RFC 3986）/MIME 识别、优先级取消任务系统与异步 I/O、辅助进程+IPC+崩溃检测（沙箱 1.x）、手写笔管线与低延迟墨迹（四平台+Wayland `tablet-v2`）、全局热键/托盘点击/原生子窗嵌入、移动端传感器、色彩管理（`T6-RFC-04`，CMYK 1.x）、动画状态机、`Render2D`/`Render3D` 内部 Render Graph（公开 API 1.x）、`Render2D` 分块图像原语、系统打印对话框、日期时间/日历/颜色/字体选择对话框（优先系统框，推翻 phase5-7 §8）。（2）**可选模块（1.0，默认关）**：`Ext::Net`（系统协议栈/动态 libcurl）、`Ext::Regex`（线性时间）、`Ext::Document`（富文本+分页，公式 1.x）、`Ext::Pdf`（Tagged PDF/PDF/UA，候选 `libHaru`，SVG 导出 1.x）、`Ext::PdfView`（ADR 对比 PDFium 与系统渲染器）、`Ext::Charts`（2D，3D 1.x）、静态图格式（WebP 解码 1.0，TIFF/BMP/ICO/TGA 可选，HEIF/AVIF 走系统解码）、`Ext::Capture`（低优）、`Ext::Midi`（1.0/2.0/UMP，OSC/HID 1.x）、`Ext::PluginHost`（CLAP/VST3[3.8+ MIT]/AU，LV2 1.x）、`Ext::Script`（QuickJS-NG 优先，WAMR 1.x；核心提供稳定插件 C ABI）、`Ext::System`（进程/外壳/缩略图/提权，我方外壳扩展 1.x）。（3）**不进 1.0**：CRDT/协同编辑、CoW 文档树/WAL（应用层），Rive、任意 SVG 路径变形、可视化效果编辑器、SVG 导出、OSC、LV2、各系统沙箱、公开 Render Graph API（1.x）。（4）**许可证事实更正**：VST3 SDK 自 3.8（2025-10-20）起改为 MIT（商标规则仍适用）；ASIO SDK（2025-10 起 GPL-3.0/专有）不内置。
- 2026-12-21 · Claude（架构）：**RFC-0030 / 0031 / 0032 Accepted**（PR #380，`T5-OPUS-A/B/C`，全部新增符号 `@stability experimental`；实现顺序：`RFC-0032` → `RFC-0030`（Windows 原型先行）→ `RFC-0031`）：（1）**`RFC-0030`（叠加窗口与透明交换链）**：透明交换链唯一权威定义（`LnvGpuAlphaMode`、`LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN`、`LnvGpuSwapchainDesc` 尾字段，供 `RFC-0029` 引用）；能力位追加至带 `size` 的 `LnvPlatformCapsEx` 尾部；Windows 自建带 `WS_EX_NOREDIRECTIONBITMAP` 的 `HWND` 再经 `SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER` 交 SDL3 3.4.22 包装（不依赖走 `DwmEnableBlurBehindWindow` 的 `SDL_WINDOW_TRANSPARENT`），跨进程点击穿透用 `WS_EX_LAYERED | WS_EX_TRANSPARENT`、不透明度走 DComp 视觉 opacity，**实现 PR 第 1 步先在 Win10 22H2/Win11 原型实测并回写结果**；Wayland 浮层依赖 `wlr-layer-shell`（GNOME/Mutter 无此协议时置顶/定位返 `UNSUPPORTED`）；跨应用悬浮窗放 1.x；（2）**`RFC-0031`（系统媒体控制）**：独立头文件 `include/lunivect/media_controls.h`，入站命令改走平台事件循环 `LNV_EVENT_MEDIA_CONTROL = 0x605u`（无独立回调），各结构均带 `size` 与 `*_default()`；含随机/循环、`reason`（用户/中断/输出丢失）与 `can_resume`、Android `LNV_MEDIA_CONTROLS_AUTO_AUDIO_FOCUS` 与可选 `LnvMediaPlaybackService`、`sampled_mono_ns` 取自 `lnv_time_now_ns()`；`window` 先销毁严格返 `LNV_ERR_PRECONDITION`；Linux 与系统偏好/portal **共用一条内部异步 D-Bus 工作线程**，Windows 动态加载 WinRT 函数不增硬依赖，Apple Audio Workgroup 归 `Audio`（`T5-REF-14`）；（3）**`RFC-0032`（单实例、打开文件与保持唤醒）**：两阶段解耦 `lnv_single_instance_acquire(ctx, ...)`（不依赖 `LnvPlatform`）+ `lnv_single_instance_attach_platform`（接入前 16 条有界 FIFO），`LnvAppDesc` 尾追加指针 `const LnvSingleInstanceDesc *single_instance`；主实例超时返 `LNV_ERR_TIMEOUT` 不双开；转发 Wayland `XDG_ACTIVATION_TOKEN` / X11 `DESKTOP_STARTUP_ID` 至 `lnv_platform_window_raise`；macOS 严守 `sun_path` 104 B 上限；统一事件 `LNV_EVENT_OPEN_FILES = 0x606u`（Cocoa 去重），移动端 URI 复用 `RFC-0025` §7 `LnvPlatformFile`；新增 `lnv_platform_set_keep_awake(platform, LnvKeepAwake)`（`OFF`/`DISPLAY`/`SYSTEM`）衔接 `KI-1095`。
- 2026-12-21 · Claude（架构）：**1.0 API 冻结前三条 P1 定案（`T5-QA-02`，`RFC-0021` 修订）**：（1）**A1（可扩展表不得按值内嵌进 `stable` 结构体）**：`LnvAllocator` 定为冻结（③类），1.x 不再追加字段，`LnvTrackingAllocator` 保持按值内嵌；`LnvFileSystem` 保持可尾部增长（①类，1.x 计划增 `stat`/目录遍历），`LnvDirFileSystem` 改为不透明对象（`lnv_dir_file_system_create(const LnvAllocator *allocator, const char *root, LnvFileSystem **out_fs)` 与 `lnv_dir_file_system_destroy(LnvFileSystem *fs)`），不再由调用方按值分配；`LnvAppDesc.theme_options` 由按值改为 `const LnvBuiltinThemeOptions *theme_options`（`NULL` 表示默认）；（2）**A3（带 `size` 描述符前向兼容）**：所有带 `size` 的描述符均须接受比库更大的 `size` 并只读已知前缀（`RFC-0021` OQ-3），修复 `src/core/pak.c` 的 `!=` 与 `src/audio/` 的 `> sizeof` 拒绝，并将对应类型加入 `check_repo.py` 的 `RFC0021_SIZE_TYPES`；（3）**A6（`stable` 聚合引用 `experimental` 类型）**：1.0 冻结前允许 `stable` 结构体/回调表出现按成员标注 `@stability experimental` 的尾部成员或槽位（`LnvEvent` 联合体成员、`LnvPlatformHostServices` 新槽位、`LnvAppDesc.prefs_flags`），被引用类型（`LnvClipboardItem`、`LnvSystemPrefs`、`LnvDragDesc`、`LnvTextInputConfig`、`LnvAppMenuItem` 等）在 `TR-ABI-01` 冻结时统一评审晋升为 `stable`；同时修 `metagen` / `tools/docs/api_reference.py` 的标记归属（`typedef` 后紧跟的 `#define` 继承其 `@stability` 并识别非 `typedef` `struct`/`union`），修订 `RFC-0021` §4.5，修正 `platform.h` / `event.h` 标记归属，并在 `check_abi.py` 增加成员级检查。
- 2026-12-22 · Claude（架构）：**RFC-0033 Accepted（每窗口帧率上限与呈现回调，管线缓存拆出）**（PR #405，`T5-OPUS-M`，`docs/rfc/0033-frame-pacing-and-pipeline-cache.md`）：（1）**扁平 API（遵循 A1）**：取消 `LnvFrameRateCap` 结构体，采用 `lnv_window_set_frame_rate_cap(window, mode, fps)` / `lnv_window_frame_rate_cap(window, out_mode, out_fps)` 与 `LnvWindowDesc` 尾部标量 `frame_rate_cap_mode`、`frame_rate_cap_fps`；（2）**预测上屏时间调度（`OQ-1 = A`）**：每窗维护 `next_target_ns`，`t + refresh_ns >= next_target_ns - refresh_ns / 2` 时才开帧并推进（非整除如 90/120 自动吸附最近 vblank，不改 `present_mode`），`LnvAppFrame::present_time_ns` 与 UI 动画采同一目标时间，推迟在输入采样前，系统拖动缩放与 `lnv_app_poll` 为明确例外；（3）**呈现回调**：每帧按 `frame_number` 递增恰好一次，移除 `LNV_PRESENT_INFO_VRR_ACTIVE`，`flags` 移至 `window_id` 后并加 `reserved` 消除尾部填充（48 字节静态断言），`ON_DEMAND` 空闲等待上限为 `min(2*refresh, 100 ms)`，Metal 系统线程回调走 64 项有界队列，第一版仅实现 DXGI 翻转模型、Metal 与具备对应扩展的 Vulkan（优先评估 `VK_EXT_present_timing`，Wayland `wp_presentation` 第一版返回 `-1`）；（4）**前置任务 `T5-PERF-07`（`KI-1112`）**：修复 SDL3 在 Windows 默认全局调用 `timeBeginPeriod(1)`（`SDL_HINT_TIMER_RESOLUTION="0"` + `lnv_sdl_pump` `MsgWaitForMultipleObjectsEx` 高精度可等待定时器），先于限帧实现；（5）**管线缓存拆出**：`§2.3`/`§4`/`OQ-2`/`OQ-3` 移出待各后端冷启动实测后另行立项并按 6 项平台事实修正。


- 2026-12-22 · 负责人：到 2026-12-25 为止，Claude 与 Neon 同步写代码（Claude 做 `T5-PLAT-04` 与 `T6-FX-03`），之后恢复为 Claude 只做架构与审查。Claude 的 PR 由没有参与编写的子代理独立审查，CI 全绿后合并。
- 2026-12-22 · Claude（架构）：RFC-0003 Rev 2 审定：Windows 上可以用 `lnv_platform_set_resize_ahead` 让实时调整回调在 `WM_SIZING` 时按即将采用的尺寸提前执行；默认关闭，`LnvApp` 只在 D3D11 和 D3D12 上开启。另增加窗口底色 `lnv_platform_window_set_background`。都是 `@stability experimental`。依据是真实鼠标输入拖动的逐帧测量（KI-300）。
- 2026-12-22 · Claude（架构）：**RFC-0033 §2.3 交换链呈现反馈接口审定**（PR #415，`include/lunivect/gpu.h`，`@stability experimental`）：新增 `LnvGpuPresentFeedback`（数组元素，无 `size`，`LNV_GPU_PRESENT_FEEDBACK_DROPPED`）、`lnv_gpu_swapchain_present_count`（公共层 `src/gpu/common/swapchain.c` 维护，resize 不重置）、`lnv_gpu_swapchain_set_present_feedback`（默认关闭，无硬件显示时间时返回 `LNV_ERR_UNSUPPORTED`）和 `lnv_gpu_swapchain_poll_present_feedback`（非阻塞，按 `present` 升序返回个数）。规则：收到第 `N` 次呈现的结果即保证更早尚无结果的呈现不会再有结果，应用层立刻以 `-1` 补发。第一版范围：DXGI（D3D11 / D3D12 翻转模型，DirectComposition 按实测）与 Metal（引用计数 64 项队列）；Vulkan 第一版返回 `LNV_ERR_UNSUPPORTED`（扩展可用性记入 RFC-0033 §3.3）。
