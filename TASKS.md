# 任务看板

> 任务规格在 `docs/tasks/phase1-taskbook.md`（Phase 0b、1）、`docs/tasks/phase2-taskbook.md`（Phase 2）、`docs/tasks/phase3-taskbook.md`（Phase 3）、`docs/tasks/phase4-taskbook.md`（Phase 4，v1.0）、`docs/tasks/phase4s-taskbook.md`（Phase 4S 稳定化，v1.0 已审定，PR #173）与 `docs/tasks/phase5-7-taskbook.md`（Phase 5–7 与 Phase R，v0.2 已审定，PR #217/#225）。本文件只记录状态。状态值：`not started` / `in progress (<名字>, 日期)` / `review` / `done (PR)` / `blocked (原因)`。

## Phase 0（架构，Claude）

| ID | 任务 | 状态 |
|---|---|---|
| T0-ARCH | Phase 0 设计文档与品牌资产 | done（2026-12-01，待复核） |
| T0-REVIEW | 非作者复核架构文档（GPT/Codex 或人类） | not started |
| T0-OWNER | 负责人决定 ⚠ 条目（见 DECISIONS.md） | not started |

## Phase 0b（PoC，Neon）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T0-POC-1 | 工具链基线 | — | done（由 Phase 1 实现回答，2026-12-04，`docs/poc/results/phase0b-answered-by-phase1.md`；ADR-0002 补记） |
| T0-POC-2 | 图形后端对比 + 着色器工具链 | T0-POC-1 | 部分 done：后端与着色器链路由 GPU-02/03/04 回答，ADR-0003 Accepted；与 D3D12 的帧时间/延迟对比 not started（Phase 6 前） |
| T0-POC-3 | SDL3 vs Win32 | T0-POC-1 | 部分 done：SDL3 后端与一致性测试（PLAT-01/02）；输入法、自定义标题栏、时间戳对比并入 T2-POC-3 |
| T0-POC-4 | 嵌入状态契约 | T0-POC-2 | done（`gpu.d3d11.embed_state`、`gpu.vulkan.embed_vulkan`、示例 embed-d3d11/embed-vulkan；`ASSUME_DIRTY` 的开销没有测） |
| T0-POC-5 | 体积与内存基线 | T0-POC-1 | 部分 done：hello-quad 对基线程序的 B-SIZE/B-MEM/B-START（BENCH-01 报告）；文本栈（FreeType、HarfBuzz）还没有，体积预算中这部分仍是估计 |
| T0-POC-T1 | 文本栈集成 | T0-POC-1 | 并入 T2-POC-T1 |
| T0-POC-L | 布局解析器原型 | T0-POC-1 | not started（Phase 3 Layout 之前；可提前做，不计入 Phase 2 DoD） |

## Phase 1（Foundation，Neon）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T1-INFRA-01 | 仓库与构建骨架 | T0-POC-1 | done（PR #1、#2，CI；含 Android 交叉编译） |
| T1-INFRA-02 | 架构守卫检查 | INFRA-01 | done（PR #2，CI：8 项检查 + 违规自测） |
| T1-DEP-01 | 第三方依赖入库与清单 | INFRA-01 | done（Claude，负责人指派。清单、校验/导入/声明脚本，以及 Vulkan-Headers、volk、VMA 入库：done（PR #7，CI）。SDL3 3.4.22：done（PR #14，随 PR #15 合并，CI）。文本栈 FreeType、HarfBuzz、SheenBidi、libunibreak：并入 T2-DEP-01） |
| T1-CORE-01 | 基础类型与错误 | INFRA-01 | done（PR #1，CI；非作者复核按负责人决定豁免，见 HANDOFF） |
| T1-CORE-02 | 分配器与句柄 | CORE-01 | done（PR #1，CI） |
| T1-CORE-03 | 容器与字符串 | CORE-02 | done（PR #1，CI） |
| T1-CORE-04 | 数学 | CORE-01 | done（PR #1 标量、PR #13 SSE2/NEON，CI；NEON 只在真机上测，不在 CI） |
| T1-CORE-05 | 日志与诊断 | CORE-03 | done（PR #2，CI；对象调试名由 GPU-01 实现，UI 节点随 UI） |
| T1-CORE-06 | 线程与任务 | CORE-03 | done（PR #2，CI） |
| T1-CORE-07 | 时钟 | CORE-04 | done（PR #1，CI） |
| T1-CORE-08 | 文件系统 | CORE-03 | done（PR #2，CI） |
| T1-CORE-09 | Context | CORE-02,05,06 | done（PR #1、#2，CI） |
| T1-IMG-01 | 图片解码模块 | CORE-02,08 | done（PR #17，CI：ADR-0011 选 Wuffs，RFC-0004；fuzz 冒烟与 ASan/UBSan 通过） |
| T1-PLAT-01 | 平台 SPI 与 SDL3 后端 | CORE-09, DEP-01 | done（PR #15，CI：Windows；Linux 在 Xvfb（X11）与 weston headless（Wayland）上，Wayland 的剪贴板因没有 seat 跳过，KI-025；RFC-0002） |
| T1-PLAT-02 | 平台一致性测试 | PLAT-01 | done（PR #15，CI：`tests/conformance/platform/`） |
| T1-GPU-01 | RHI 公共层 | CORE-09 | done（PR #3，CI） |
| T1-GPU-02 | D3D11 后端 | GPU-01, GPU-04 | done（PR #4 主体、PR #12 设备丢失后恢复与宿主纹理导入（RFC-0001），CI） |
| T1-GPU-03 | Vulkan 后端 | GPU-01, GPU-04 | done（PR #8，CI：Linux 与 Windows 上在 lavapipe 运行，Linux 普通构建开验证层（含同步验证）；本机另在 RTX 4070 上通过。Xlib、Wayland、Android 交换链与 Vulkan 1.1/1.2 设备未测试（KI-021）；设备丢失后重建 Phase 2） |
| T1-GPU-04 | 着色器工具 shaderc | DEP-01 | done（PR #5、#6，CI：DXBC 由 fxc 生成并在 D3D11 上运行，SPIR-V 经 spirv-val，MSL 经 Metal 编译器；生成物不一致时 CI 失败；SPIR-V 随 PR #8 在 Vulkan 上运行，MSL 未在 Metal 设备上运行，见 KI-019） |
| T1-GPU-05 | Golden 测试框架 | GPU-02 或 GPU-03 | done（PR #5，CI：D3D11 7 个场景；Vulkan 7 个场景随 PR #8） |
| T1-APP-01 | App 模块最小版 + 示例 | PLAT-01, GPU-02, GPU-03 | done（PR #16，CI：Windows；Linux 在 Xvfb 与 weston 上跑 `conformance.app` 与 `example.hello_quad`。App 模块、`lnv_gpu_swapchain_wait`、平台实时调整尺寸回调、示例 hello-quad / embed-d3d11 / embed-vulkan。B-IDLE 的 ETW 测量随 BENCH-01；拖动尺寸与多窗口的体验验收待负责人，KI-026） |
| T1-BENCH-01 | 基准框架 | APP-01 | done（PR #21，CI 跑自测；`tools/bench`、报告 Schema、基线程序、开发机上的第一份报告；PresentMon/ETW 因无管理员权限未测量，KI-029；热启动超预算，KI-030） |
| T1-AMAL-01 | 合并发行版生成器 | CORE-*, GPU-01 | done（PR #18，CI：`tools/amalgamate`，配置档 core 与 render2d；Core/GPU 测试在合并版上运行） |
| T1-AND-01 | Android 无头构建 | GPU-03 | done（PR #11，CI：交叉编译与 `shared.exports`；由 merge-on-green 自动合并。验收在真机上完成：小米 14 Pro（Adreno 750），NDK r30 构建，Golden 7 个场景与 lavapipe 参考图相比 0 个超差像素；模拟器结果只作参考，见 KI-023。设备测试不在 CI，KI-010） |
| T1-BRAND-01 | 图标导出 | INFRA-01 | done（PR #20，CI：`tools/brand/export.py`，resvg 0.50.0；Windows CI 任务生成并核对尺寸与哈希，上传制品 `icons`） |
| T1-DOC-01 | 功能矩阵与 API 参考骨架 | CORE-01 | done（PR #19，CI：`check_repo` 第 9 项核对 `LNV_ERR_NOT_IMPLEMENTED` 登记，`tools/docs/api_reference.py` 生成 `docs/api/reference/`） |

## Phase 2（Render2D、Text、UI 核心、Metal、Gallery v1；Neon 主要开发）

> 规格与执行顺序见 `docs/tasks/phase2-taskbook.md`。RFC 由 Claude 写（T2-RFC-04 例外：Neon 起草、Claude 审定，DECISIONS.md 2026-12-06）；其余默认由 Neon 领取。

**任务队列（Neon，按顺序；规则见 AGENTS.md §3 第 7 条）**：
1. T2-TEXT-01 的 PR 2–4（段落排版 → 光标与选择 → 光栅化与轮廓，含 `fuzz_font`；PR #53 审查里标着"放到下一个 PR"的 `HB_NO_BITMAP` 问题在 PR 2 处理）；
2. T2-R2D-02（裁剪、图层、路径与离屏、自定义着色器）：不依赖 Text，可以和 1 交替做；
3. T2-RFC-04（Animation 公共 API）：Neon 按 RFC 模板和 Animation 设计文档起草，Claude 审定后才能实现；
4. T2-R2D-03（字形绘制，需要 T2-TEXT-01）；
5. T2-POC-T2（彩色 Emoji，需要 T2-TEXT-01）；
6. T2-ANIM-01（需要 RFC-04 被接受）；
7. T2-META-01、T2-UI-01 及之后：等 Claude 的 RFC-03。

**更新（2026-12-08，RFC-0011 Accepted）**：上面 1–6 已完成。接下来：
1. T2-PLAT-03 和 T2-META-01：都只依赖 RFC-0011，可以交替做；PLAT-03 里 Core 的两处类型（`LnvSystemCursor` 移到 `core/event.h`、新增 `LnvWindowHit`）先合入，UI-01 要用；
2. T2-UI-01：按 RFC-0011 §十六 拆成 5 个 PR；
3. T2-UI-02 与 T2-APP-02（APP-02 还依赖 PLAT-03）；
4. T2-GAL-01，然后 T2-AI-01、T2-BENCH-02。

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T2-RFC-01 | Render2D 公共 API；GPU 的 Phase 2 增补（RFC，Claude） | — | done（GPU 部分 RFC-0005，PR #31；Render2D 部分 RFC-0007，2026-12-05） |
| T2-RFC-02 | Text 公共 API（RFC，Claude） | POC-T1 | done（RFC-0008，2026-12-05） |
| T2-RFC-03 | UI 核心 API；App 增补（RFC，Claude） | RFC-01 | done（RFC-0011，2026-12-08） |
| T2-RFC-04 | Animation 公共 API（RFC；Neon 起草，Claude 审定） | — | done（RFC-0010，PR #59，2026-12-06） |
| T2-GPU-01 | RHI 增补：纹理数组、时间戳查询、Vulkan 设备重建 | RFC-01 | done（PR #29、#34、#35，CI） |
| T2-MTL-01 | Metal 后端（含 ADR-0012） | RFC-01 | done（PR #38、#40、#41、#42，CI：macOS `macos-clang-debug` 在 `Apple Paravirtual device` 开 `MTL_DEBUG_LAYER=1` 通过；未在真机 Apple Silicon、Intel Mac、iOS 上测试；GPU 计时按 KI-038 不在 T2-MTL-01 实现） |
| T2-R2D-01 | Render2D：图元、批处理与图集 | RFC-01, GPU-01 | done（PR #49、#50、#52，CI：WARP/lavapipe/Metal 三后端 1.0/1.25/1.5/2.0 多 DPI Golden 一致；含 §11 第一行场景基准报告；未在 Android 实机上运行 Render2D） |
| T2-R2D-02 | Render2D：裁剪、图层、路径与离屏 | R2D-01 | done（PR #60、#61、#62、#63，CI：WARP/lavapipe/Metal 三后端 `r2d_v2` 四 DPI Golden 一致，硬件 RTX 4070 D3D11/Vulkan 32 项通过；未在 Android 实机上运行） |
| T2-R2D-03 | Render2D：字形绘制 | R2D-01, TEXT-01 | done（PR #67、#72，CI：WARP/lavapipe/Metal 三后端 `r2d_text_{100,125,150,200}` 多语言四 DPI Golden 通过；硬件 RTX 4070 D3D11/Vulkan 通过；DirectWrite 对比度校准报告与 128 px 三角化基准已入库；未在 Android 实机上运行） |
| T2-DEP-01 | 文本栈入库（FreeType、HarfBuzz、SheenBidi、libunibreak） | 负责人确认下载 | done（Claude，PR #25，CI。负责人 2026-12-04 确认下载） |
| T2-POC-T1 | 文本栈 PoC（即 T0-POC-T1） | DEP-01 | done (PR #27) |
| T2-TEXT-01 | Text 模块核心 | RFC-02 | done（PR #53、#54、#56、#57、#58，CI：Windows 4 配置、Linux 4 配置含 fontconfig/ASan/TSan、macOS、Android `shared.exports` 与 libFuzzer `fuzz_font`/`fuzz_text_layout`；Unicode 17.0.0 核对见 `docs/text/unicode-conformance.md`；macOS Core Text 与 Android `AFontMatcher` 留各自平台文本任务） |
| T2-POC-T2 | 彩色 Emoji PoC（即 PoC-T2） | TEXT-01 | done（PR #65，CI；详见 `docs/poc/results/poc-t2.md`） |
| T2-TEXT-02 | 彩色字形 | POC-T2, R2D-03 | done（PR #70、#71、#72，CI：COLRv1/COLRv0/CBDT/sbix 与 UTS #51 Emoji 呈现方式、Render2D RGBA8 软配额字形页与 `r2d_color_text_{100,125,150,200}` 三后端四 DPI Golden 全过，硬件 RTX 4070 D3D11/Vulkan 通过，`seguiemj.ttf` 32 px 0.148 ms / 128 px 1.284 ms；未在 Android 实机上运行） |
| T2-ANIM-01 | Animation 基础 | RFC-04 | done（PR #64、#68、#72，CI） |
| T2-META-01 | 元数据管线 `tools/metagen` | RFC-03 | done（PR #81，CI） |
| T2-UI-01 | UI 核心 | RFC-03, META-01, R2D-01, TEXT-01, ANIM-01 | done（PR #83、#84、#85、#86、#88，CI；节点树、8 层属性与动画层、主题与样式缓存、两遍布局与 7 容器、事件/焦点/命令/手势、数据绑定/弹出层/语义树/绘制与标题栏命中测试；全部 4 个 Windows 预设 + Linux + macOS + Android + 基准通过） |
| T2-UI-02 | Phase 2 控件 | UI-01, R2D-03 | done（PR #91、#92、#94，CI；全部 14 个 Phase 2 基础控件 `Window`/`Panel`/`Text`/`Icon`/`Button`/`CheckBox`/`RadioButton`/`Switch`/`ProgressBar`/`Slider`/`Tooltip`/`Image`/`Canvas`/`TextField`、`LNV_WIDGETS_BASIC`、PR #93 公共接口、`fuzz_text_field` 与跨后端 Golden `ui_widgets_p1_100`/`p2_100`/`p3_text_100`；真实中文/日文/韩文输入法验收留 Gallery/人工验收，KI-025） |
| T2-APP-02 | App 接入 UI | UI-01, PLAT-03 | done（PR #89，CI；App 承载 `LnvUi`、宿主服务、三个窗口命令、自定义标题栏命中接线、`hello-ui`/`embed-ui` 与 `tests/configs/embed-ui`） |
| T2-GAL-01 | Gallery v1 | UI-02, APP-02 | 代码 done（PR #95，CI）；30 分钟交互体验验收 `blocked (待负责人验收)` |
| T2-AI-01 | `SKILL.md` 与 `llms.txt` v0 | META-01, APP-02 | done（PR #96，CI；根目录 `SKILL.md`/`llms.txt`/`llms-full.txt` 由 `tools/metagen` 生成并经 CI `doc.skill.examples` 编译链接全部示例） |
| T2-BENCH-02 | 基准扩展与启动时间分解（KI-030） | GPU-01, GAL-01 | 代码与 R1 实机报告 done（PR #76、#99，CI）；R2 参考设备性能核对 `blocked (待负责人验收)`（RK-04） |
| T2-POC-3 | 平台 PoC 剩余部分（输入法、标题栏、时间戳） | — | done（PR #73、#74、#75，CI；详见 `docs/poc/results/poc-3.md` 与 ADR-0004） |
| T2-PLAT-03 | Platform 增补：打开 URL、自定义标题栏命中测试（Windows 子类，ADR-0004 决策 6）；Core 的 `LnvSystemCursor` 移动与 `LnvWindowHit` | RFC-0011 | done（PR #79、#80，CI；Windows 子类实测通过，Linux/macOS `SDL_SetWindowHitTest` 与真机 Win11 贴靠布局留真机验收） |
| T2-AND-02 | Android 窗口 PoC（PoC-7 剩余部分） | 负责人确认下载 GameActivity（已批准，DECISIONS.md 2026-12-05） | done（Neon，2026-12-05；小米 14 Pro Android 16 / Adreno 750 实体机实测通过，见 `docs/poc/results/poc-7.md`；未在其他 Android 机型/API 26–35/模拟器测试） |

## Phase 3（Opus 路线：Audio、Media 音频、扩展控件、Layout v1、验证应用与基准、AI 评测集）

> 规格与执行顺序见 `docs/tasks/phase3-taskbook.md`。

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T3-ADR-01..03 / ADR-0016 | Audio/Media/DSP/重采样器选型 ADR（ADR-0013–0016） | — | done（PR #102、#104、#105、#108，Accepted） |
| T3-RFC-01..04 | Phase 3 公共 API RFC（RFC-0012–0015） | ADR-0013–0015 | done（PR #103、#106、#109、#112，Accepted） |
| T3-DEP-01 | Audio / Media 第三方依赖入库与许可核验 | ADR-0013–0016 | done（PR #113，CI） |
| T3-AUD-01 | Audio 核心引擎、4 模式、`BITPERFECT` 与内容时钟 | RFC-0012, DEP-01 | done（PR #114，CI）；硬件 `BITPERFECT` 回采 `blocked (待负责人验收)` |
| T3-AUD-02 | Audio DSP 节点、KISS FFT、波形金字塔与 BPM | AUD-01 | done（PR #115，CI；BPM 检测 2026-12-26 删掉，见 `docs/decisions/2026-12-26-remove-bpm-and-code-buffer.md`）；变速变调盲听 `blocked (待负责人验收)` |
| T3-MED-01 | Media 音频解码（Layer 1–3）、元数据解析与 Feeder | RFC-0013, AUD-01 | done（PR #117，CI） |
| T3-UI-03 | `ListView` 虚拟化与 `SplitView`（`LNV_WIDGETS_EXTENDED`） | RFC-0014 | done（PR #107，CI） |
| T3-UI-04 | `Menu`/`ContextMenu`、`Dialog`、`TabView` 与 Gallery 页 | UI-03 | done（PR #110，CI） |
| T3-LAY-01 | Layout v1 词法/语法/绿红 CST/增量解析/格式化 | RFC-0015 | done（PR #116，CI） |
| T3-LAY-02 | Layout v1 语义、绑定字节码、`.lnvlb` 与 `layoutc` | LAY-01 | done（PR #118、#121，CI；KI-053 10k 行解析已降至 16.87 ms 并结项） |
| T3-LAY-03 | Layout v1 运行时加载器、绑定 VM 与差量热重载 | LAY-02, UI-04 | done（PR #119，CI） |
| T3-LAY-04 | 组件的参数可以绑定数据（`RFC-0044`）：`{ Card; title = bind "user.name"; }`，也能双向；`when = param "x"` 按值判断 | LAY-03 | done (CI)（PR #532；`docs/handoff/2026-12-28-T3-LAY-04-component-binding.md`） |
| T3-VAL-01 | `apps/player-demo` 与 Phase 3 基准套件（`T3-BENCH-03`） | AUD-02, MED-01, UI-04, LAY-03 | done（PR #120，CI）；`player-demo` 体验验收 `blocked (待负责人验收)` |
| T3-AI-02 | `SKILL.md` v1 与 30 任务 AI 评测集 | LAY-03, AUD-02 | done（PR #122、#129、#176，CI；agy、Claude Code 29/30 及 Gemini 网页版 3 轮 30/30（附隔离与相似度说明）已入库；外部付费多模型额度待负责人决定） |

### Phase 3 待负责人验收项

| 项 | 状态 | 说明 |
|---|---|---|
| `BITPERFECT` 硬件回采 | `blocked (待负责人验收)` | SPDIF / USB 硬件环回 16/24-bit 逐样本校验（`02-audio.md` §10） |
| 变速变调盲听 | `blocked (待负责人验收)` | 0.5×–2.0× 独立变速与 ±12 半音变调音质评估（`01-reference-apps.md` §3） |
| `player-demo` 体验验收 | `blocked (待负责人验收)` | 2 万首曲库、波形/频谱、信号链展示与播放控制实机体验（`apps/player-demo/`） |
| Opus 迁移 | `blocked (待负责人验收)` | Opus 为负责人独立项目（`DECISIONS.md` R-18），待负责人决定仓库位置与迁移方式 |

## Phase 4（Animation 时间线、Windows UIA、LSP、背景视频、Game2D、Lunivect Rhythm、Opus 迁移准备——全部开发任务已完成）

> 规格与执行顺序见 `docs/tasks/phase4-taskbook.md`（v1.0）。全部开发任务已合并至 `main` 且 CI 全绿（截至 2026-12-13）；实机/硬件验收项单列于下方“Phase 2–4 汇总待负责人验收项”并归口至 Phase R `TR-VAL-01`（原 `T4S-VAL-01`）。

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T4-POC-01 | PoC-8：精确输入时间戳与音游时间链路（Raw Input / HID） | — | done（PR #125，CI） |
| T4-POC-02 | PoC-9：Media Foundation + D3D11 NV12 零拷贝硬解、软解回退、设备丢失恢复与 CI runner 能力探测 | — | done（PR #124，CI） |
| T4-ADR-01 | 修订 `ADR-0008` 转 Accepted（Media 视频后端、软解回退/Linux 基线、CI 测试视频与跨图形 API 零拷贝矩阵） | T4-POC-02 | done（PR #127，Accepted 2026-12-10） |
| T4-ADR-02 | `ADR-0017`（LSP JSON-RPC、字幕/资源包与 Game2D 可选扩展依赖选型） | — | done（PR #133，Accepted 2026-12-10） |
| T4-RFC-01 | `RFC-0016`：Animation 时间线（Storyboard）公共 API | — | done（PR #126，Accepted 2026-12-10） |
| T4-RFC-02 | `RFC-0017`：无障碍平台桥与语义树增补 | — | done（PR #128，Accepted 2026-12-10） |
| T4-RFC-03 | `RFC-0018`：精确输入时间戳与 Raw Input 通道 | T4-POC-01 | done（PR #134，Accepted 2026-12-10） |
| T4-RFC-04 | `RFC-0019`：Media 视频解码、`LnvMediaPlayer`、字幕与 `VideoView` 公共 API | T4-ADR-01 | done（PR #135，Accepted 2026-12-10） |
| T4-RFC-05 | `RFC-0020`：Game2D 核心模块公共 API 与 `specs/lnvpak-format.md` | T4-ADR-02, T4-RFC-03 | done（PR #137、#146，Accepted 2026-12-10） |
| T4-DEP-01 | 入库 `dav1d 1.5.5` 纯 C AV1 软件解码器依赖 | T4-ADR-01 | done（PR #131，CI） |
| T4-ANIM-02 | Animation 时间线（Storyboard 多轨道编排与标记事件） | T4-RFC-01 | done（PR #132，CI） |
| T4-A11Y-01 | Windows 无障碍桥（UI Automation Provider）与语义树完善 | T4-RFC-02 | done（PR #150、#152、#156，CI；Narrator/NVDA 人工听读 `blocked (待负责人验收)`） |
| T4-LSP-01 | Layout v1 语言服务器 `lnvl-ls`（LSP）与增量性能优化 | T4-ADR-02 | done（PR #139、#141、#171，CI；`B-LSP-INC` P95 4.1 ms ≤ 20 ms；语义缓存差分 fuzz 留下一 PR） |
| T4-PLAT-04 | 独立 Raw Input / HID 精确输入时间戳后端 | T4-POC-01, T4-RFC-03 | done（PR #138，CI；1000 Hz 实机键盘抖动 `blocked (待负责人验收)`） |
| T4-MED-02 | Windows 视频解码（MF + D3D11 零拷贝/软解回退）与 `LnvMediaPlayer` 核心 | T4-ADR-01, T4-RFC-04 | done（PR #153、#154、#155，CI；1 小时视频硬解长稳 `blocked (待负责人验收)`） |
| T4-MED-03 | 字幕解析（SRT/WebVTT）与 `VideoView` 控件 | T4-MED-02 | done（PR #157、#158、#161，CI） |
| T4-MED-04 | macOS、Android 与 Linux 视频解码路径 | T4-MED-02 | done（PR #162，CI；Android/macOS 真机硬件解码 `blocked (待负责人验收)`） |
| T4-G2D-01 | Game2D 核心模块（固定步长、输入映射、Sprite、Camera2D、TileMap、粒子、碰撞、`.lnvpak`） | T4-ADR-02, T4-RFC-05, T4-RFC-03 | done（PR #143、#147、#148、#149，CI） |
| T4-VAL-02 | Lunivect Rhythm 原创 4K 下落式音游验证应用与谱面编辑器 | T4-G2D-01, T4-ANIM-02, T4-PLAT-04 | done（PR #160，CI；240 Hz 实机/1h 游玩/外测校准 `blocked (待负责人验收)`） |
| T4-VAL-03 | Opus 迁移准备（背景视频、Storyboard、osu! 只读导入与 10k 帧长稳） | T4-MED-02, T4-MED-03, T4-MED-04, T4-ANIM-02, T4-A11Y-01 | done（PR #167，CI；72h 实机长稳与外部 Opus 仓库迁移 `blocked (待负责人验收)`） |
| T4-BENCH-04 | Phase 4 性能与长稳基准套件（`B-LSP-INC`/`B-G2D-RHYTHM`/`B-MEDIA-VIDEO`） | T4-LSP-01, T4-MED-02, T4-VAL-02 | done（PR #163、#164、#171，CI；R2 设备与硬件长稳 `blocked (待负责人验收)`） |
| T4-AUDIT-01 | 解析器静态审查中低危修复与 `KI-056`–`KI-065` 收尾 | — | done（PR #159、#164–#166、#168–#170、#172、#174、#175，CI） |

### Phase 2–4 汇总待负责人验收项（归口至 Phase R `TR-VAL-01`，原 `T4S-VAL-01`）

| 项 | 来源阶段 | 状态 | 说明 |
|---|---|---|---|
| Gallery 30 分钟体验（含真机中/日/韩输入法） | Phase 2 | `blocked (待负责人验收)` | `T2-GAL-01`、`KI-025` |
| R2 参考设备性能核对（及无虚拟适配器启动/PresentMon） | Phase 2 | `blocked (待负责人验收)` | `T2-BENCH-02`、`RK-04`、`KI-029`/`KI-030` |
| `BITPERFECT` 硬件回采 | Phase 3 | `blocked (待负责人验收)` | `T3-AUD-01`，SPDIF / USB 16/24-bit 逐样本校验 |
| 变速变调听感评估 | Phase 3 | `blocked (待负责人验收)` | `T3-AUD-02`，0.5×–2.0× / ±12 半音 |
| `apps/player-demo` 体验验收 | Phase 3 | `blocked (待负责人验收)` | `T3-VAL-01`，2 万首曲库与播放体验 |
| Narrator / NVDA 真机听读验收 | Phase 4 | `blocked (待负责人验收)` | `T4-A11Y-01`，Gallery 全控件屏幕阅读器 |
| 1 小时视频硬解长稳验收 | Phase 4 | `blocked (待负责人验收)` | `T4-MED-02`，Windows MF + D3D11 零拷贝 |
| Lunivect Rhythm 240 Hz 实机验收 | Phase 4 | `blocked (待负责人验收)` | `T4-PLAT-04` / `T4-VAL-02`，含 1000 Hz 键盘抖动与 1h 游玩 |
| Opus 72 小时长稳与外部仓库迁移 | Phase 3–4 | `blocked (待负责人验收)` | `T4-VAL-03`、`DECISIONS.md` R-18 |
| iPad 上打字、拖光标、放短片 | Phase 7 | 负责人试过，2026-12-31：“都正常” | `T7-IOS-01`，提交 `e9921e74f`；按 4 下删完四个表情；光标从第 30 个字拖到第 19 个；短片每秒 59.7 张漏 0 张 |
| iPhone、iPad 上用旁白，安卓上用 TalkBack，各走一遍 | Phase 7 | `blocked (待负责人验收)` | `T7-A11Y-01`；只自动查过，未经真人听；照 `docs/validation/04-screen-readers.md` 做，各五分钟 |
| Android / macOS 真机视频硬解验收 | Phase 4 | `blocked (待负责人验收)` | `T4-MED-04`（含 Apple Silicon Metal 真机核对 `KI-039`） |

## Phase 4S（稳定化：API/ABI 冻结、文档、SDK、macOS 升 Tier 1 与 G-07 长时 Fuzz；不单独发布）

> 规格见 `docs/tasks/phase4s-taskbook.md`（PR #173）。按负责人 2026-12-14 决定（`DECISIONS.md`、`ROADMAP.md`），1.0 范围扩大至 Phase 5–7，Phase 4S 已完成的工作全部保留；原发布相关任务 **`T4S-REL-01`、`T4S-SEC-02`、`T4S-BRAND-01`、`T4S-VAL-01`** 已迁至 **Phase R**（分别对应 `TR-REL-01`、`TR-SEC-02`、`TR-BRAND-01`、`TR-VAL-01`）。

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T4S-PLAN-01 | 起草并审定 Phase 4S 任务书 `docs/tasks/phase4s-taskbook.md` | — | done (CI)（PR #173，v1.0 已审定） |
| T4S-SPEC-01 | 1.0 稳定范围清单（`specs/1.0-stable-scope.md`） | — | done (CI)（PR #177、#188，Accepted；Phase R `TR-ADR-01` 扩面） |
| T4S-RFC-01 | `RFC-0021`：宿主接口表演进机制（`TD-004`）与 1.0 C ABI 规则 | T4S-SPEC-01 | done (CI)（PR #178，Accepted） |
| T4S-ADR-01 | `ADR-0018`：1.0 ABI 门禁工具、静态安装依赖（`KI-024`）与 SDK/合并发行版方案 | T4S-SPEC-01 | done (CI)（PR #180，Accepted） |
| T4S-API-01 | 1.0 范围模块公共 API 审阅、冻结、`@stability` 标注、OQ-6/OQ-7 与 `TD-004`/`TD-017` | T4S-SPEC-01, T4S-RFC-01 | done (CI)（PR #182、#184、#185、#188） |
| T4S-GPU-01 | GPU API（`gpu.h`）后端适配审查：D3D12 与 OpenGL ES 3.0（含 WebGL 2.0 差异） | T4S-API-01 | done (CI)（PR #216，2026-12-14；审查报告 `docs/rendering/04-backend-fit-d3d12-gles3.md`，B-01–B-10 定案见 PR #216 评论与 RFC-0022） |
| T4S-ABI-01 | 1.0 C ABI 兼容性基线与 CI 门禁 | T4S-ADR-01, T4S-API-01 | done (CI)（PR #186、#194） |
| T4S-MAC-01 | macOS `Core Text` 系统字体发现与 `CFStringTokenizer` SA 断行 | — | done (CI)（PR #203、#208；Apple Silicon 真机目视归 `TR-VAL-01`） |
| T4S-MAC-02 | macOS Tier 1 能力补齐（APFS 大小写、Core 线程 CI、反证检查与 CI 对齐） | T4S-MAC-01 | done (CI)（PR #204；Apple Silicon 真机 Metal 验证归 `TR-VAL-01`） |
| T4S-PLAT-01 | 跨平台已知缺陷清理（`KI-008`、`#164`、`KI-009`/`TD-009`、`KI-011`/`012`/`013`/`016`、`#166`） | — | done (CI)（PR #183、#189、#190；`KI-056` Wayland CI 持续观察中） |
| T4S-SEC-01 | 不可信输入解析器加固（含 osu! 设备名变体与自审）与 27 目标长时间 Fuzz 门禁 | T4S-PLAT-01 | done (CI)（PR #181、#187、#191–#193、#198–#202、#223、#240；G-07 27/27 目标全饱和 PASS） |
| T4S-LIC-01 | 许可证审计、`THIRD_PARTY_NOTICES.txt`（含 `KI-031`）与 `LICENSE`/`TRADEMARK.md` | — | done (CI)（PR #195、#199；2026-12-14 负责人完成法律终审并改版权人为 `cux-rn`，见 PR #215） |
| T4S-PERF-01 | 1.0 性能回归门槛建立、体积分解、着色器按后端裁剪与基准复测 | — | done (CI)（PR #209、#210、#211、#213；R2 与无干扰参考机复测归 `TR-VAL-01`） |
| T5-PERF-02 | CI 体积与性能自动报告（MSVC `/MAP` + Linux `nm --size-sort` 三配置分解、`check_regression.py` 只报告不拦截、`01-budget.md` 补静止 GPU=0% 与三配置口径） | T4S-PERF-01 | done (CI)（PR #384，手动合并；首批 Release 共享库基线：最小窗口 Win 2.05 / Linux 未 strip 3.86 MiB，典型 UI 5.30 / 8.54 MiB，全功能 7.48 / 11.44 MiB） |
| T5-PERF-03 | SDL3 子系统裁剪（逐个核对未用到的 camera/haptic/sensor/SDL_gpu/SDL_render 等并关闭，给出前后数字对比；当前最小窗口 Win 2.05 MiB 中 SDL3 占约 1.2 MiB / 60%） | T5-PERF-02 | done (CI)（Neon，PR #403，2026-12-22） |
| T5-PERF-04 | Linux 体积归因改用链接器 map（`-Wl,-Map` 按目标文件归因，消除全功能 3.8 MiB 未归类），并同步报告 strip 后体积 | T5-PERF-02 | done (CI)（Neon，PR #404，2026-12-22） |
| T5-PERF-05 | 体积报告与 `main` 基线做差值比较（跑稳后定阈值），补 macOS 体积统计与“空闲 CPU/GPU 为零”“冷启动” CI 测量 | T5-PERF-02 | implemented（Claude，2027-01-02，PR #551；与 `main` 的差值对比 PR #404。macOS 的体积、冷热启动、空闲由 `macos.yml` 的 `numbers` 每周量，只报告；冷启动在虚拟机上误差大，没有在真的 Mac 上量过） |
| T5-PERF-06 | Linux 启用 `-ffunction-sections -fdata-sections` 与 `--gc-sections` 函数级裁剪，并评估 macOS `-dead_strip` 与 Android（Claude 实测最小窗口 strip 后：`#403` `3,464,800 B` → `3,214,240 B`；`#403` + `SDL_DYNAMIC_API=0` `2,991,440 B` → `2,537,344 B`） | T5-PERF-03, T5-PERF-04 | done (CI)（Neon，PR #408、#420，2026-12-23；最小示例 4.6 MB → 3.9 MB） |
| T4S-TEST-01 | 未测路径补测与 `docs/status/feature-matrix.md` 全量收敛 | T4S-MAC-02 | done (CI)（PR #207） |
| T4S-SDK-01 | SDK 打包、静态安装修复（`KI-024`）与合并发行版 `ui`/`full` 配置档 | T4S-ADR-01, T4S-ABI-01, T4S-MAC-02 | done (CI)（PR #196、#197、#206；CI 验证打包过程可复现，编译产物可复现已在本机 Windows MSVC 验证、未在 Linux/macOS 验证） |
| T4S-DOC-01 | 1.0 完整文档包（API 参考、教程、`SKILL.md` `#152`、迁移指南 `0.x-to-1.0.md`） | T4S-API-01 | done (CI)（PR #205） |
| T4S-REL-01 (prep) | 发布检查脚本、CHANGELOG 生成器与发布检查单准备部分 | T4S-DOC-01 | done (CI)（PR #214；正式 RC 与发布已迁至 `TR-REL-01`） |

---

## 当前任务顺序（2026-12-29 起，三个大段）

> 决定见 `docs/decisions/2026-12-23-claude-solo-development.md` 、`docs/decisions/2026-12-23-base-only-scope.md`、`docs/decisions/2026-12-25-optional-modules-after-1.0.md` 和 `docs/decisions/2026-12-26-software-features-out-of-1.0.md`。各任务的状态以下面各表为准。
> 只做各种软件都需要的基础资源、控件和效果；不移植、不重写任何现有软件。

一个大段一个分支、一个 PR（`docs/decisions/2026-12-29-big-local-steps.md`）。

1. **看得见的东西**：玻璃、窗口材质、色彩和 HDR、SVG、3D 视图、动画状态机。已合入（PR #539）。
2. **各个平台**：iOS（`T7-IOS-01`）和苹果平台的读屏已合入（PR #541）；Android（`T7-AND-01`，连同 TalkBack 和内部渲染图 `T6-REF-02`）已合入（PR #546）；macOS（`T7-MAC-01`，PR #550）和 Windows ARM64（`T7-WIN-01`）做完、等合入，然后 Linux；和别的程序之间的拖放（`T5-REF-01` 第 6–8 项里余下的）、Linux 的透明窗口和窗口材质（`T6-FX-09`）、Android 和 Wayland 的宽颜色窗口（`T6-REF-01` 第 6 批余下的）随平台做。
3. **修登记过的问题，然后发布**（Phase R）。

## 之前的任务队列（2026-12-14 扩大 1.0 范围与 `17-gaps.md` 归口后顺序，Neon）

> 规格见 `docs/tasks/phase5-7-taskbook.md`（v0.2，含 §8 `17-gaps.md` 全量 27 项归口表）。活跃模块 ≤ 3，待审 PR ≤ 6。

1. **安全与质量门禁**：`T5-QA-01`（Gemini 审查全批次核实修复与 `KNOWN_ISSUES` 逐条化迁移 `#248`）、`T5-SEC-01`（#220）与 `T4S-SEC-01` G-07 27/27（#240）均已 `done (CI)`；`T5-QA-02`（Gemini 第 3 批修复已合入 #329–#333、#336、#337、#339、#340、#342、#346、#354、#355、#360，第 4 批核实分诊完成、首个修复 PR #373 待审）`in progress`；剩余 `T5-SEC-02`（OSV-Scanner、`clang-tidy`、MSVC `/analyze`、`.clang-format`、`CONTRIBUTING.md` DCO）；
2. **Phase 6 3D 主线**：`T6-GPU-01`（#226、#268–#270）、`T6-GPU-02`（D3D12 #274–#277）、`T6-R3D-01/02`（#278–#284）、`T6-S3D-01`（Scene3D + `ModelImport` #285–#288）均已 `done (CI)`；剩余 `T6-VAL-01`（Viewport3D + Model Viewer + 3D 基准，待 `T5-UI-07` 完成）；
3. **Phase 5 专业控件、桌面平台与检查器**：`T5-UI-06`（#299–#302、#341）、`T5-UI-08`（#306、#310、#313、#317）与 `T5-UI-08-P5`（#323、#345）、`T5-PLAT-01`（#314、#316、#319、#328、#347–#352、#357、#371）、`T5-RFC-02`（`RFC-0026` #308）、`T5-RFC-03`（`RFC-0028` #321）与 `T5-ADR-01`（`ADR-0021` #266）均已 `done (CI)`；`RFC-0023` Revision 6（#370）已 Accepted；`T5-UI-05`（补完 PR #335、#338、#341、#344 已合入，`KI-280`–`KI-282` 待关闭）、`T5-UI-07`（DockSpace 剩余切片）与 `T5-WB-05`（`LnvUndoStack` #372 已合入）`in progress`；随后推进 `T5-EXT-01`（`CodeEditor` 等）、`T5-WB-01`–`06`、`T5-DEV-01`（`Lunivect::Inspect`）、`T5-EXT-02` → `T5-VAL-01`（Binary Viewer）；
4. **Phase 7 GLES 3.0、触控手势、移动端、非 Windows 无障碍与 Win ARM64**：`T7-ADR-01`（`ADR-0020` #264）、`RFC-0027`（#304）与 `T7-RFC-01`（`RFC-0025` #324）均已 `Accepted`；`T7-GPU-01`（GLES 3.0 / GL 3.3：#326、#327、#334、#343、#353、#364、#368、#369 已合入）与 `T7-AND-01`（Part 1 #356、Part 2a #361、Part 4 #363 已合入）`in progress`；随后推进 `T7-TOUCH-01`、`T7-IOS-01`、`T7-A11Y-01`、`T7-WIN-01` → `T7-COMPAT-01`；
5. **统一 1.0 发布（Phase R）**：`TR-ADR-01` → `TR-ABI-01`、`TR-DOC-01`、`TR-SEC-01`、`TR-SEC-02`、`TR-BRAND-01`、`TR-DIST-01`、`TR-VAL-01` → `TR-REL-01`（`v1.0.0`）。

## Phase 5（专业控件、桌面平台补齐、检查器、UIA 富文本与 Binary Viewer，目标版本 `0.5`）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T5-PLAN-01 | 起草并审定 Phase 5–7 与 Phase R 任务书 `docs/tasks/phase5-7-taskbook.md`（含 `01-budget.md` §5 3D 预算草案） | PR #215 | done (CI)（PR #217） |
| T5-PLAN-02 | 纳入 `17-gaps.md` 全部 27 项查漏条目并逐项归口至任务书（含 1.0 必做项与 1.x 延后理由） | T5-PLAN-01 | done (CI)（PR #225） |
| T5-QA-01 | Gemini 按模块缺陷审查逐批核实与修复（每条确认缺陷先写失败测试再修并建 KI） | T5-PLAN-01 | done (CI)（PR #224、#227–#237、#241–#243、#247–#253、#256–#262、#271；覆盖 tools/Core/Platform/App/Game2D/Animation/UI/Text/Docs/Audio/Media/Layout/GPU 全量批次与 `KNOWN_ISSUES` 逐条化迁移 #248） |
| T5-QA-02 | Gemini 第 3 批及后续审查结果逐批核实与修复（每条确认缺陷先写失败测试再修并建 KI；3D/GLES3 部分以 `T6-QA-01` 编号提交） | T5-QA-01 | in progress (Neon, 2026-12-20；第 3 批 PR E #329、PR F #330、PR A #331、PR G #332、PR D #333、PR C #336、PR J #337、PR B #339、PR I #354 及跟进 #340、#342、#346、#355（`KI-299`）、#360 已合入；第 4 批核实分诊完成，`43-widgets` Part 1 PR #374（`KI-1018`–`KI-1028`）已合入，`44-layout` PR #373（`KI-1005`–`KI-1017`）、`41-platform` PR #381（`KI-1040`–`KI-1057`、`KI-1095`）待审) |
| T5-SEC-01 | 早期接入 GitHub CodeQL（C/C++、Python）与 OpenSSF Scorecard 工作流并按 KI 清理告警（批次 0–1） | T5-PLAN-01 | done (CI)（PR #220；另 PR #222 发布私密安全漏洞报告渠道 `SECURITY.md`） |
| T5-SEC-02 | 接入 OSV-Scanner 依赖漏洞扫描、`clang-tidy`、MSVC `/analyze`、`.clang-format` 与 `CONTRIBUTING.md` DCO（`17-gaps.md` #19/#26/#27） | T5-SEC-01, T5-PLAN-02 | not started（不进 1.0；`.clang-format` 和 DCO 条款归 `TR-DOC-01`） |
| T5-RFC-01 | `RFC-0023`：Phase 5 专业控件公共 API、元数据与 UIA 富文本补齐 | T5-PLAN-01 | done (CI)（PR #221、#255，定为 Accepted；含 `T5-RFC-01b` 跨规范复核 14 项修订与 §2.7.1 多视口定案，头部状态行随 `T5-UI-05` 首个提交更新；后续修订 Revision 3 #301、Revision 4 #303、Revision 5 #335 均已合入；Revision 6（§12，`T5-EXT-01` 第一批扩展控件精确 C API，`Timeline` 更名 `TimelineView`、`Rev6-OQ-1`–`3` 定案）PR #370 于 2026-12-21 Accepted） |
| T5-RFC-02 | `RFC-0026`：桌面平台集成补齐（多窗口元数据/MIME 剪贴板/对外拖放/托盘/系统偏好/Locale）与运行时检查器 `Lunivect::Inspect` 公共 API | T5-PLAN-02 | done (CI)（PR #308，定为 Accepted；OQ-1=B 负责人裁定，OQ-2/3/4=A GPT/Codex 审定） |
| T5-RFC-03 | `RFC-0028`：桌面工作台基础设施（命令源扩展、图标注册、声明式菜单模型/`MenuBar`/macOS 桥接、`ToolBar`/`StatusBar`、两段连按键位与 fuzz、`CommandPalette`、`LnvUndoStack`、三层原子设置存储与 fuzz、文档标签脏/固定/MRU）+ `RFC-0026` §7 补 4 个 macOS 菜单角色 | T5-RFC-02, T5-UI-06 | done (CI)（PR #321，2026-12-20 Claude 审定为 Accepted；OQ-1/2/3/4 均定案为 A，详见 `DECISIONS.md`） |
| T5-PLAT-01 | 桌面平台集成补齐：多窗口元数据（位置/尺寸约束/图标/置顶/父子模态）、macOS 原生全局菜单栏（`NSMenu`）、多格式 MIME 剪贴板、对外拖放、可选托盘、高对比度/强调色/减少动画跟随与系统 Locale/RTL（`17-gaps.md` #5/#6/#7/#8/#12/#14/#16） | T5-RFC-02 | done (CI)（Neon, 2026-12-21；Part 1 多窗口元数据 #314、Part 2 跨窗 IME #316、Part 3a 通用 MIME 剪贴板 #319、Part 3b BMP 图片剪贴板与 `fuzz_clipboard_bmp` #328、Part 4a Locale 列表/文字方向/RTL 镜像 #347 与原生 BCP-47 查询 #348、Part 4b 系统偏好跟随 #349、Part 5 系统托盘 #350、Part 6 对外拖放 Win32 OLE #351 与 macOS/X11/Wayland #357、Part 7 macOS `NSMenu` #352、DnD 测试去抖 #371（`KI-1002`）均已合入；外部 PR #312 未合入。未测试：macOS 真机（跨进程拖放、托盘、`NSMenu`）、sway/mutter 上的 Wayland、带 AppIndicator / XDG Desktop Portal 的真实 Linux 桌面；`KI-185`（`text/html` 与 Windows `HTML Format` 转换）open；Android 端 Locale/系统偏好接入归 `T7-AND-01`（`KI-297`）；真机中日韩输入法与多屏混合 DPI 归 `TR-VAL-01`） |
| T5-PLAT-04 | Windows 拖动缩放时内容与边框同步、窗口底色（`RFC-0003` Rev 2，KI-300）与真实鼠标验收程序 `tests/manual/` | T5-PLAT-01 | done (CI)（Claude，PR #402，2026-12-22）；负责人拖动手感验收 `blocked (待负责人验收)` |
| T5-DEV-01 | 把界面的结构、位置和主要属性导出成文字，给测试和 AI 用（`RFC-0026` §8 的快照部分）。运行时检查器和调试叠加层不进 1.0 | T5-RFC-02 | done (CI)（Neon 写、Claude 审，2026-12-28，见 `docs/handoff/2026-12-28-T6-FX-07-text-effects.md`） |
| T5-ADR-01 | `ADR-0021`：Binary Viewer 反汇编库依赖选型（Capstone 等） | T5-RFC-01 | done (CI)（PR #266，Accepted；Capstone 5.0.9） |
| T5-UI-05 | `TextArea`、`ComboBox`、`Toast`、`SpinBox`、只读 `RichText`、输入框右键菜单、内置文案覆写表、全控件 RTL Golden 与 Windows UIA 富文本补齐（关闭 `#156`） | T5-RFC-01 | in progress (Neon, 2026-12-21；核实发现多项 `RFC-0023` 契约未落地并重开，登记 `KI-280`–`KI-282`；补完 PR 已全部合入：`TextArea` 与共用编辑核心 + `RFC-0023` Rev5 #335、`ComboBox`/`Toast` #338、`RichText`/`SpinBox` 随 #341、可输入/可筛选 `ComboBox` #344；`KI-280`–`KI-282` 的状态文件尚未关闭（#344 审查注明合并后可关闭 `KI-281`），关闭前保持 in progress；`TextArea` 超长单行性能见 `KI-295`) |
| T5-UI-06 | 虚拟化数据控件：`TreeView`、`TableView`（后台排序）、`PropertyGrid` | T5-UI-05 | done (CI)（Neon, 2026-12-21；首批 #299–#302；重开后按 `RFC-0023` §11 补齐的 `TreeView`/`TableView`/`PropertyGrid` 与 PR H 修复 #341 已合入，`KI-283` fixed；未在真实 Android/iOS/macOS 硬件测试） |
| T5-UI-07 | 工作区停靠系统：`DockSpace`（多面板、浮动窗、布局序列化与 `fuzz_dock_layout`） | T5-UI-06 | in progress (Neon, 2026-12-20；RFC-0023 Rev4 PR #303、前置 JSON PR #305、Step 1 PR #307、Step 2 布局 JSON 与 fuzz PR #309、Step 3 Part 1 单 UI 多视口 PR #311、Step 3 Part 2 原生浮窗宿主 PR #315、Step 3 Part 3 `load_layout` 浮动窗恢复 PR #318（`KI-403`）已合入；DockSpace/多视口审查修复随 `T5-QA-02` PR C #336；指针拖出成窗、跨窗停靠引导与拖回：2027-01-01 做完（Claude，PR #550，RFC-0023 §2.7），负责人 2027-01-02 在 Windows 11 上用手试过，正常；没有做的两样在 `KI-2301`、`KI-2302`；次级浮动窗口 UIA；真机多屏混合缩放拖动与重启恢复归 `TR-VAL-01`) |
| T5-UI-08 | 默认主题（Dark/Light）与专业控件高颜值视觉升级（Part 1 矢量图标与 `KI-400`；Part 2 主题层级与状态打磨；Part 3 专业控件与 Gallery 视觉升级；Part 4 多 DPI/RTL/焦点验收；纯内部不破 ABI） | T5-UI-06 | done (CI)（Neon, 2026-12-20；Part 1 PR #306、Part 2 PR #310、Part 3 PR #313、Part 4 125%/200% 多 DPI/RTL/Dark/Light Golden 与完整可见性验收 PR #317 均已合入；macOS conformance 偶发超时登记为 KI-402） |
| T5-UI-08-P5 | `T5-UI-08` Part 5：默认外观再提一档（侧边栏左对齐矢量图标、强调色节制、1–2 px 单层行级焦点框且保留高对比度强度、`PropertyGrid` 按内容自适应列宽与拖动记忆、代码/数值等宽字体、标题栏基线对齐；纯内部不改公共 API） | T5-UI-08 | done (CI)（Neon, 2026-12-20；PR #323 已合入；`#323` 审查遗留的分隔线/边框物理像素对齐 PR #345 已合入） |
| T5-WB-01 | 命令扩展（`shortcut_second`、勾选/单选/标签/图标、枚举与监听）+ `lnv_ui_icon_register` + `LnvKeymap`（两段连按、AltGr/IME 抑制、`fuzz_keymap_json`）（`RFC-0028` §11 PR 1） | T5-RFC-03 | done (CI)（Neon，PR #421、#428，经 #435 合入，2026-12-23） |
| T5-WB-02 | `LnvMenuModel` + 窗口内 `MenuBar` + `LnvApp` 绑定与 macOS `NSMenu` 自动归位桥接（`RFC-0028` §11 PR 2） | T5-WB-01, T5-PLAT-01 | done (CI)（Neon 起草，Claude 修改；PR #431，2026-12-23；剩余小问题见 `KI-373`、`KI-374`、`KI-375`；未在 macOS 真机上测试，`KI-332`） |
| T5-WB-03 | `ToolBar` + `StatusBar`（`RFC-0028` §11 PR 3） | T5-WB-01 | done (CI)（Neon，PR #429，2026-12-23；没有用读屏软件试过） |
| T5-WB-04 | `CommandPalette`（模糊匹配、`LnvPaletteQuery *` 引用计数取消令牌，`RFC-0028` §11 PR 4） | T5-WB-01 | done (CI)（Neon，PR #430，2026-12-23；列表刷新时的操作见 `KI-330`；没有用读屏软件试过） |
| T5-WB-05 | `LnvUndoStack`（Core）+ `LnvSettings`（Core，三层原子设置存储与 `fuzz_settings_json`）（`RFC-0028` §11 PR 5） | T5-RFC-03 | done (CI)（Neon、Claude，`LnvUndoStack` PR #372；`LnvSettings` PR #422，经 #435 合入，2026-12-23）；`TextField`/`TextArea` 空栈防穿透专项测试 not started |
| T5-WB-06 | 文档标签增强（脏圆点、固定与 `"pinned"` JSON、MRU `Ctrl+Tab`）+ Gallery Workbench 演示页与 §8.5 工作台接口补齐（`RFC-0028` §11 PR 6） | T5-UI-07, T5-WB-02–05 | done (CI)（PR #534、#535；§8.5 标题/图标 API、浮窗标题回调与三项默认值助手由 Neon 写、Claude 审，2026-12-28；没有用读屏软件试过，见 `docs/handoff/2026-12-28-T5-WB-06-document-tabs.md`、`docs/handoff/2026-12-28-T5-REF-12-text-motion-binding.md`） |
| T5-UI-11 | 应用自己写控件，第 1、2 部分（`RFC-0043` §4–§8、§10）：能滚动的基类 `ScrollArea`，从有状态的控件派生不再崩溃，取得文本引擎、字体、主题令牌和剪贴板，默认样式规则，通知读屏软件 | T7-TOUCH-01 | done (CI)（Claude，PR #505、#510，2026-12-26；没有用真的读屏软件试过，见 `docs/handoff/2026-12-26-T5-UI-11-scroll-area.md`、`docs/handoff/2026-12-26-T5-UI-11-part-2.md`）（1.0 · 核心 `UI`） |
| T5-UI-12 | `.lnvl` 认识应用的控件：`LnvLayoutSchema`、`layoutc --widgets`、`lnvl-ls`（`RFC-0043` §9） | T5-UI-11 | done (CI)（Claude，PR #513，2026-12-27，见 `docs/handoff/2026-12-26-T5-UI-12-lnvl-widgets.md`）（1.0 · `Layout`） |
| T5-UI-13 | 指南“怎么写一个完整的控件”、例子、没有窗口的测试宿主、生成的主题令牌表；换一个没看过源码的 AI 再做一次盲测（`RFC-0043` §12、§14.3） | T5-UI-11, T5-UI-12 | done (CI)（Claude，PR #515，2026-12-27，见 `docs/handoff/2026-12-27-T5-UI-13-widget-guide.md`；§14.3 的盲测做了：十条要求都做到，查出的缺口在 `T5-UI-14`；换成节点图再测一次，正在做）（1.0 · 文档） |
| T5-UI-14 | 第二次盲测查出的缺口（`RFC-0043` §17）：`ScrollArea` 认识等高的行，读屏的行由核心做；说停在哪里、转到第 n 行；整像素的内容框；默认样子；滚动条占多宽；排一段文字；等宽字体的格子；SDK 里的链接 | T5-UI-13 | done (CI)（Claude，PR #515，2026-12-27，见 `docs/handoff/2026-12-27-T5-UI-14-rows-and-cells.md`；没有在 Android、iOS 和真的读屏软件上测过）（1.0 · 核心 `UI`） |
| T5-UI-15 | 第三次盲测（节点图）查出的缺口，界面那一半（`RFC-0043` §18）：`ScrollArea` 的内容能平移和缩放；光标马上换（`KI-2203`），抓手；用代码选中 `TextField` 的文字；启用以后马上能得到焦点；事件的路由写在头文件里；高对比度的令牌；测试宿主；指南 | T5-UI-14 | done (CI)（Claude，PR #520，2026-12-27，见 `docs/handoff/2026-12-27-T5-UI-15-pan-zoom.md`）（1.0 · `UI`） |
| T5-EXT-01 | 扩展控件第一批：`CodeEditor`、`TerminalView`、`TimelineView`、`WaveformView`、`SpectrumView` | T5-UI-05, T5-UI-06 | not started（不进 1.0，由软件自己写；合入过的构建骨架和 `CodeEditor` 存储核 2026-12-26 删掉，见 `docs/decisions/2026-12-26-remove-bpm-and-code-buffer.md`；API 见 `RFC-0023` Revision 6） |
| T5-EXT-02 | 逆向与图视图扩展：`HexView`（4 GB 映射）、`MemoryView`、`DisassemblyView`、`GraphView`、`NodeEditor` | T5-ADR-01, T5-UI-06 | not started（不进 1.0，由软件自己写） |
| T5-VAL-01 | `apps/binary-viewer` 验证应用与 Phase 5 基准套件 | T5-UI-07, T5-EXT-01, T5-EXT-02 | not started（不做） |

### 参考应用（Opus）框架能力工作包（2026-12-21 登记；Opus 为公开独立开源项目，`DECISIONS.md` R-18）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T5-OPUS-A | 叠加窗口：逐像素透明交换链（与 `RFC-0029` §7.1 共用 GPU API）、点击穿透、不透明度、不抢焦点（`RFC-0030` Accepted） | RFC-0029, RFC-0030 | implemented（Windows PR #395，2026-12-22 负责人用真的鼠标验收过；macOS PR #550；Linux 的 X11 和 Wayland、Vulkan 和 GLES3 PR #551。Wayland 上置顶、自己定位置、不抢焦点返回 `LNV_ERR_UNSUPPORTED`，见 `docs/decisions/2027-01-02-platform-scope.md`。未在真的 Mac 和真的 Linux 桌面上测试） |
| T5-OPUS-B | 全平台系统媒体控制：Win SMTC、macOS/iOS Now Playing + 远程命令、Linux 异步 MPRIS（`dlopen` D-Bus）、Android `MediaSession` + 前台服务 + iOS 后台音频（`RFC-0031` Accepted） | RFC-0031 | implemented（Windows、Linux PR #398、#416；iOS、macOS PR #541；Android PR #546） |
| T5-OPUS-C | 单实例检测、内部本地 IPC 参数转发、前台激活与入站打开文件事件（含 macOS `openFile`、文件关联启动与 Android Intent）（`RFC-0032` Accepted） | RFC-0032 | in progress（Windows、Linux、macOS 单实例与打开文件事件 PR #383、#432 已合入；macOS 去重见 `KI-1097`，Android 见 `KI-1098`） |
| T5-OPUS-E | UI 子树离屏纹理源（像素尺寸、mipmap + 三线性采样器、live/manual 刷新、`hide_source`、借用纹理句柄；已并入 `RFC-0029` §3.7） | RFC-0029 | done (CI)（第 23 批；`RFC-0053` 换了做法：控件 `MirrorView` 把源再画一遍，不开贴图，所以没有 mipmap、刷新方式和 `hide_source`） |
| T5-OPUS-G | 滚动与封面网格（`RFC-0037`）：①滚轮单位与触控板标志 ②弹簧平滑滚动、`ScrollView` 滚动条、细滚动条样式、`contentInsets` ③`ListView` 网格 | T5-UI-06 | in progress（Claude；①滚轮单位与②平滑滚动 PR #437、共用滚动条 PR #438 已合入；`contentInsets` PR #443 与③网格 PR #444 已合入；macOS CI 通过；未在 Wayland 和触屏上测试） |
| T5-OPUS-I | 异步图片提供器（自定义 URL scheme、私有惰性线程池、面积平均缩放、内存 LRU、失败缓存与失效，RFC-0034） | RFC-0034（PR #407） | done (CI)（Neon，PR #407、#410，2026-12-22）；GIF 和 WebP 见 `T6-FX-11` |
| T5-OPUS-M | 帧率上限（每窗口 120/60/30/跟随屏幕）与呈现回调（`RFC-0033` Accepted；管线缓存持久化已拆出，见 §6） | T5-PERF-07 | done (CI)（Neon，PR #405、#413、#415，2026-12-23；Vulkan、GLES3 的呈现反馈返回 `LNV_ERR_UNSUPPORTED`） |
| T5-OPUS-N | 文本属性补齐（`letterSpacing`/`fontFeatures`/缩字号适配）与运行时语言切换批量重算全部 `tr()` 绑定 | T5-UI-05 | done (CI)（Claude，PR #454，2026-12-23；含 macOS；`RichText` 不跟随字体和语言，见 `KI-393`） |
| T5-OPUS-Q | 运行时改键 `LnvKeymap`（复用已 Accepted 的 `RFC-0028` §4，直接跟踪 `T5-WB-01`） | T5-WB-01 | done (CI)（随 `T5-WB-01`，PR #421） |
| T5-OPUS-P | 播放器：播完、循环、高解析与接歌修正；`RFC-0036` 播放队列（无缝接歌、交叉淡化、CUE 分轨、独占输出、播放中换设备） | T3-MED-01 | in progress（Claude；修正 PR #436、剪辑过的 MP4 画面时间 PR #439 已合入；`RFC-0036` 播放队列第 1 步 PR #450、第 2 步（同一条流上的下一首、片段、逐曲增益、A–B 循环）PR #455、第 3 步（不同格式的无缝、交叉淡化）PR #460 与 #465 已合入；macOS CI 通过；没有在真实声卡上测试） |
| T5-OPUS-S | 跨平台文件系统监视（Win `ReadDirectoryChangesW` / macOS FSEvents / Linux inotify，结果回投主线程；`RFC-0035` Accepted） | — | done (CI)（PR #440，Windows、Linux；macOS 的 CI 只在合入前的一个提交上跑过 Release，Debug 没有跑；已知限制 `KI-371`、`KI-388`、`KI-390`、`KI-391`） |
| T5-OPUS-T | 屏保默认行为修复（`KI-1095`）与按需防休眠 / 挂起唤醒 API（`RFC-0032` §2.3） | — | in progress（Windows、macOS、Linux 已合入，PR #381、#383；Linux/iOS 的 `SYSTEM` 返回 `UNSUPPORTED`，Android `NOT_IMPLEMENTED` 见 `KI-1098`） |
| T5-OPUS-U | 外部音频引擎托管验证（F64→S32 `BITPERFECT` 位精确与 DoP、双输出并发运行、可配置增益斜坡） | — | not started（不进 1.0，由用到它的软件验证） |

## Phase 6（GPU 扩展、D3D12、Render3D、Scene3D、Viewport3D 与 Model Viewer，目标版本 `0.6`）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T6-RFC-01 | `RFC-0022`：GPU 扩展（深度/模板、MSAA、Cube、计算、间接绘制、`2D_ARRAY` RT）与 `T4S-GPU-01` B-01–B-10 适配修订 | T4S-GPU-01 | done (CI)（PR #218、#226、#244，Accepted；状态行与 `DECISIONS.md` 已随 #226 同步，`T6-RFC-01b` 跨规范复核 10 项修订与 `Rev-OQ-1`–`3` 定案随 #244 合入） |
| T6-ADR-01 | `ADR-0019`：D3D12 后端选型、D3D11/D3D12 选择规则与嵌入契约（R-13） | T4S-GPU-01, T6-RFC-01 | done (CI)（PR #219、#254、#255，Accepted；`T6-ADR-01b` 14 项官方规范复核修订与 `05-context` §4.1 同步随 #254 合入，`Rev-OQ-1/2` 定案措辞随 #255 合入） |
| T6-ADR-02 | `ADR-0022`：3D 模型导入依赖选型（`cgltf` 与 OBJ） | — | done (CI)（PR #263，Accepted） |
| T6-RFC-02 | `RFC-0024`：Render3D、Scene3D 与 Viewport3D 公共 API | T6-RFC-01, T6-ADR-02 | done (CI)（PR #265，Accepted） |
| T6-DEP-01 | 3D 第三方依赖入库（`cgltf` 及可选 `D3D12MA`） | T6-ADR-01, T6-ADR-02 | done (CI)（PR #267：`cgltf` v1.15 与 `D3D12MA` v3.3.1） |
| T6-GPU-01 | RHI 公共层与既有三后端落地 `RFC-0022`（含 `specs/abi-1.0.json` 刷新与 `KI-073` 修复） | T6-RFC-01 | done (CI)（PR #226、#268、#269、#270） |
| T6-GPU-02 | D3D12 后端实现、DXIL 工具链、嵌入契约 `gpu_d3d12.h` 与 Golden | T6-ADR-01, T6-DEP-01, T6-GPU-01 | done (CI)（PR #274、#275、#276、#277；未在 Windows ARM64 上测试） |
| T6-R3D-01 | Render3D 核心（6a–6c：网格、相机、反向 Z、MSAA、PBR、光照、IBL、CSM 阴影、四后端 Golden） | T6-RFC-02, T6-GPU-01, T6-GPU-02 | done (CI)（PR #278、#279、#280、#283；GLES 3.0 / GL 3.3 测试与 Golden 随 `T7-GPU-01` PR #353 接入） |
| T6-R3D-02 | Render3D 进阶（6d–6f：骨骼蒙皮、变形目标、后处理、3D 粒子、自定义着色器） | T6-R3D-01 | done (CI)（Neon, 2026-12-16；PR #281、#282、#284：Phase 6d–6f 全部通过；GLES 3.0 / GL 3.3 测试随 PR #353 接入；GPU 计算粒子同帧 `burst()+step()` 语义与 CPU 路径统一 PR #358（`KI-298`）与派发边界种子复位 PR #367 已合入） |
| T6-S3D-01 | Scene3D 与 `Lunivect::Ext::ModelImport`（`cgltf`/OBJ + `fuzz_gltf`/`fuzz_obj`） | T6-DEP-01, T6-R3D-02 | done (CI)（PR #285、#286、#287、#288；`s3d_hierarchy_blend.png` Metal 参考图已随 #288 替换为 macOS CI 真实输出；GLES 3.0 / GL 3.3 Golden 随 PR #353 接入） |
| T6-VAL-01 | `Viewport3D`、例子 `examples/model-viewer` 与 3D 性能基准（`B-R3D-MODEL`、`B-R3D-VOXEL`）（`RFC-0024` §5，2026-12-29 收窄） | T6-S3D-01, T5-UI-07 | done (CI)（PR #539），2026-12-29：控件、`prepare` 回调、例子、两项基准（R1 实测在 `01-budget.md` §5.3；核显、手机未测）；负责人 2026-12-30 在 Windows 上看过例子，都正常；手机上的触摸没有试过，见 `docs/handoff/2026-12-29-big-visual.md` §13 |
| T6-RFC-03 | `RFC-0029`：视觉效果、材质与动效补齐（图层/背景滤镜、液态玻璃、辉光、混合模式、文字/描边/填充、2D 粒子/3D 层、窗口材质、减少透明与动效、`Lunivect::Ext::Lottie`） | T6-R3D-02, T7-GPU-01 | done (CI)（`RFC-0029` Accepted，PR #378、#382、#392） |
| T6-RFC-04 | 色彩管理 RFC（ICC、Display P3、HDR 输出、主题与画布色彩空间，目标 1.0；`RFC-0029` OQ-5 #25） | T6-RFC-03 | `docs/rfc/0055-color-management.md`（Accepted，2026-12-29，分支 `claude/big-visual`，还没有 PR） |
| T6-RFC-05 | 渲染线程 RFC（`RFC-0029` OQ-6 #47；架构师 2026-12-29 改成先量，达不到标准就不做原型） | T6-RFC-03 | done：`docs/rfc/0057-render-thread.md`，结论 **1.0 不做**（没有窗口时能搬走的最多占一帧的 8.5 %，没有场景掉帧；真窗口里 D3D11 的 Present 的 P99 最多 0.14 毫秒，D3D12 的 1.65–2.70 毫秒，过了标准的第一条，结论由架构师看了数字以后定；2026-12-30）。2026-12-31 在 iPad 真窗口、两台安卓上画到纹理、平板真窗口量了：没有场景说明要做，手机真窗口随后也量了，架构师定 1.0 不做；`T6-REF-02` 做完用 `icons` 再量一次（RFC-0057 §4） |
| T6-FX-01 | Core 平滑圆角、Oklab/OKLCH 色彩 API 与渐变色空间（`RFC-0029` §2.1–2.2） | T6-RFC-03 | done (CI)（Neon，PR #386，2026-12-22） |
| T6-FX-02 | Core 路径运算 `core/path_ops.h`（布尔、偏移、描边转路径、化简、弧长采样；`RFC-0029` §2.3） | T6-RFC-03 | done (CI)（Neon，PR #392、#397，2026-12-22；扫描后的修正在待审分支） |
| T6-FX-03 | Render2D 图层滤镜链、阴影/发光缓存、颜色矩阵/色调、Photoshop 样式、复合蒙版与 3D LUT + `fuzz_cube_lut`（`RFC-0029` §3.1–3.3） | T6-RFC-03, T6-FX-01 | done (CI)（Claude；第 1、2 部分 PR #406、#417 已合入；渐进模糊、方向与缩放模糊、置换、卷积、斜面和浮雕是 `RFC-0052`，第 23 批；图层样式和蒙版用已有的拼，写在 `docs/guides/02-render2d-and-text.md` §2.7） |
| T6-FX-03b | `.cube` 调色文件解析器（1D 与 3D）+ `fuzz_cube_lut`，输出 `LNV_FILTER_COLOR_LUT` 的纹理布局（`RFC-0029` §3.2.2） | T6-FX-03 第 2 部分 | done (CI)（Neon，PR #419，经 #435 合入，2026-12-23） |
| T6-FX-04a | Render2D 辉光 `LNV_FILTER_BLOOM`，接到控件的 `filter`、布局文件与动画（`RFC-0029` §3.4） | T6-FX-03, T6-FX-10a | done (CI)（Claude，PR #466，2026-12-24；Metal 参考图 PR #472；没有在手机、平板上测速度） |
| T6-FX-04b | Render2D 帧反馈、网格扭曲、自定义滤镜模式、内置效果与光效预设、UI 子树离屏纹理源（`RFC-0029` §3.5–3.7） | T6-FX-04a, T7-GPU-01 | done (CI)：自定义滤镜和二十种内置效果（`RFC-0052`，第 23 批），光效写在指南里；网格扭曲 `lnv_canvas_push_warp_layer`、把界面再画一份的控件 `MirrorView`（`RFC-0053`，第 23 批）；帧反馈不进 1.0 |
| T6-FX-05 | Render2D 背景滤镜、Backdrop Root、液态玻璃与设备丢失恢复（`RFC-0029` §4） | T6-FX-01, T6-FX-03, T7-GPU-01 | done (CI)（Claude；背景滤镜 PR #418 与液态玻璃 PR #425 已合入；自适应着色 `lnv_effect_legible`、背景放大镜 `lnv_effect_magnify`（`RFC-0054`，第 24 批）；静态背景复用决定不做，数字见 `RFC-0029` §4） |
| T6-FX-06 | Render2D 完整 Porter-Duff/扩展混合模式、描边增强、网格/菱形/图案填充与渐隐边缘蒙版（`RFC-0029` §5.1–5.4） | T6-FX-01, T6-FX-02, T6-FX-05 | done (CI)（Render2D 部分 PR #517，2026-12-27，`docs/handoff/2026-12-27-T6-FX-06-strokes-fills.md`；控件的 `edgeFade` 与 `lnv_scroll_area_push_view` PR #531，2026-12-28，`docs/handoff/2026-12-28-T6-FX-06-edge-fade.md`） |
| T6-FX-07 | Text 装饰扩展（`RFC-0045` §4，随 `T5-REF-12` 做）、文字效果与逐字形动画（`RFC-0029` §5.5，`RFC-0048`） | T6-FX-03 | done (CI)（装饰线扩展 `RFC-0045` §4：`done (CI)`，Neon 写、Claude 审，2026-12-28，见 `docs/handoff/2026-12-28-T5-REF-12-text-motion-binding.md`；文字效果 `RFC-0048`：描边字、渐变字、逐字出现、卡拉 OK、跑马灯 `done (CI)`，Neon 写、Claude 审并重写了画法，2026-12-28，见 `docs/handoff/2026-12-28-T6-FX-07-text-effects.md`） |
| T6-FX-08 | 2D 透视/3D 图层、`Render3D` 嵌入视图、2D 粒子与粒子文字（`RFC-0029` §6.1–6.2） | T6-FX-03, T6-R3D-02 | done (CI)：粒子和粒子文字 done (CI)（`RFC-0051`，第 21 批）；倾斜和翻面的卡片 `TiltView` done (CI)（`RFC-0053`，第 23 批）；3D 视图是 `T6-VAL-01` 的 `Viewport3D` |
| T6-FX-09 | GPU 透明交换链、`Platform` 窗口材质（`RFC-0029` §7、`RFC-0054` §4；`LnvSystemPrefs.reduced_transparency` 移到 `T6-FX-10a`） | T6-RFC-03, T6-FX-05 | Windows：implemented（Claude，2026-12-29；替身测试通过，负责人当天在 Windows 11 上看过 `examples/material-demo`，样子正常；未在 Windows 10、多显示器和关掉透明效果时测试，见 `docs/handoff/2026-12-29-big-visual.md` §3）；macOS：implemented（Claude，2027-01-01；GitHub 的 macOS 26 虚拟机上用例通过，未在真的 Mac 上测试，见 `docs/handoff/2027-01-01-macos.md` §2）；Linux：透明窗口 implemented（PR #551，未在真的桌面上测试），窗口材质不做（`RFC-0054` §4，各个桌面没有共同的接口） |
| T6-FX-10a | 控件的阴影、滤镜与毛玻璃：`boxShadow`、`filter`、`backdropFilter`、令牌、布局写法、减少透明效果（`RFC-0029` §6.4） | T6-FX-03, T6-FX-05 | done (CI)（Claude，PR #458，2026-12-24；Metal 参考图 PR #463；Metal 上几层阴影重叠处的色带见 `KI-2018`） |
| T6-FX-10 | 其余的 UI 效果：液态玻璃控件、吸顶、动效/过渡/减少动画修订（`RFC-0029` §6.3、§8） | T6-FX-10a, T6-FX-02 | done (CI)（入场、退场、移动与共享元素动效 `RFC-0046`：`done (CI)`，Neon 写、Claude 审，2026-12-28，不启用不链接，见 `docs/handoff/2026-12-28-T5-REF-12-text-motion-binding.md`；`ListView`、`TreeView` 的行动画 `RFC-0047`：`done (CI)`，2026-12-28，见 `docs/handoff/2026-12-28-T6-FX-07-text-effects.md`；吸顶 `RFC-0050`：`done (CI)`，Neon 写、Claude 审并重写 `ScrollView` 那部分的算法，2026-12-28，见 `docs/handoff/2026-12-28-T6-FX-10-sticky.md`；液态玻璃控件 `GlassView` `RFC-0054` §3：`done (CI)`，2026-12-29，见 `docs/handoff/2026-12-29-big-visual.md`） |
| T6-FX-11 | 从图片取颜色、会动的 GIF/APNG/WebP、控件 `AnimatedImage`（`RFC-0049`；设计令牌导入工具不进 1.0） | T6-FX-01 | done (CI)（Neon 写、Claude 审查并重写取颜色和控件，2026-12-28；`docs/handoff/2026-12-28-T6-FX-11-moving-images.md`） |
| T6-FX-12 | `Lunivect::Ext::Lottie` 纯 C17 子集模块、`fuzz_lottie` 与全后端 Golden（`RFC-0029` §9.4；SVG 子集另开 RFC） | T6-FX-03, T6-FX-06 | not started（不进 1.0，1.0 之后再做） |

## Phase 7（OpenGL ES 3.0 / GL 3.3 后端、手势与移动端适配、非 Windows 无障碍、Windows ARM64 与低端兼容，目标版本 `0.7`）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T7-ADR-01 | `ADR-0020`：OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用兼容后端与着色器策略 | T4S-GPU-01, T6-RFC-01 | done (CI)（PR #264，Accepted；配套 `RFC-0027` PR #304 亦已 Accepted） |
| T7-RFC-01 | `RFC-0025`：移动端平台层（Android `GameActivity` / iOS `UIKit`）、多点触控手势与非 Windows 无障碍 API | — | done (CI)（PR #324，Accepted，2026-12-20） |
| T7-GPU-01 | OpenGL ES 3.0 / 桌面 OpenGL 3.3 共用后端实现、`gpu_gles3.h` 与 Golden | T7-ADR-01, T6-GPU-01 | in progress (Neon, 2026-12-21；已合入：Part 1 / 3a 地基与 `shaderc` GLSL ES 300/330 输出 #326、Part 2 / 3b 着色器/管线/渲染通道/交换链/设备恢复 #327、Part 3c Wayland `compatible_surface`/状态缓存/Android `AUTO` 回退 #334、`ClipTable` 收敛与 Render2D GLES3 Golden/基准及桌面 `AUTO` 回退 #343、Render3D/Scene3D/UI 的 GLES3 测试与 30 张 Mesa 参考图及双 Adreno 真机 `golden.gles3` 55/55 #353、`RFC-0027` 嵌入 API `gpu_gles3.h` #369、`KI-1000` X11 回退修复 #364、Android Vulkan 旋转表面优先 `IDENTITY` `preTransform` #368（`KI-1001`，`TD-027`）；剩余：任务书交付项 `examples/embed-gles3`（仓库中尚无）与 Android `EGLImage` 外部视频纹理导入；嵌入导入未在 Android 真机测试；背景模糊无公共 API/RFC 未实现；Mali/PowerVR 未测（`KI-021`）；`KI-296` open) |
| T7-TOUCH-01 | 多点触控高级手势（Pinch/Rotate/Swipe）与 `ScrollView`/`ListView` 触控惯性滚动（`17-gaps.md` #10） | T7-RFC-01 | in progress (Claude, 2026-12-26，写完，审查过；没有在真机上试过，见 `docs/handoff/2026-12-26-T7-TOUCH-01-gestures.md`) |
| T7-AND-01 | Android 完整平台适配（`GameActivity`、IME/软键盘/方向/触觉、字体/断行、音频/媒体、Vulkan→GLES3 回退与 **Prefab AAR**；接入 `lnv_locale_android_jni_`（`KI-297`）与 `lnv_system_prefs_android_jni_` 并在两台测试机验证：切换系统语言后收到 `LNV_EVENT_LOCALE_CHANGED`、`ar-Latn` 判为 LTR；切换动画缩放和高对比度后收到 `LNV_EVENT_SYSTEM_PREFS_CHANGED`） | T7-RFC-01, T7-GPU-01 | implemented (untested on Android 14、15) (Neon, 2026-12-21；真机测试基线 #325；已合入：Part 1 `GameActivity` 骨架与 `examples/android-hello` #356、Part 2a IME 镜像/insets/方向/触觉 #361、Part 4 系统字体发现与东南亚文字字典断行（API 31+）#363，均有真机实测记录（见各自 `docs/handoff/2026-12-21-T7-AND-01-*.md`）；Part 2b UI 安全区/IME 镜像同步/预测性返回 #362、Part 3 首选语言/系统偏好/主题事件 #365、Part 6 双 ABI Prefab v2 AAR #366 也已合入；Claude，2026-12-31，PR #546：帧节拍、刷新率和从输入到看见的延迟（KI-2275）做完，两台真机上量过，`docs/handoff/2026-12-31-android.md`；后一半：检查程序、声音焦点、锁屏播放控制、`content:` 文件、剪贴板、切换语言（`KI-297`）、硬解画面、广色域和 HDR 窗口做完，两台真机自检 0 处不对；动画缩放和高对比度要改系统设置，没有真机验证；TalkBack（声音还没有人听过）、AAR 和指南（`docs/guides/10-android-app.md`、`examples/android-app`）做完) |
| T7-IOS-01 | iOS 完整平台适配（`UIKit`、Metal、IME/软键盘/方向/触觉、音频/媒体、**`PrivacyInfo.xcprivacy`** 与 **`XCFramework`/SPM** CI；负责人有 iPhone 15 Pro Max / iPad Pro 2024 无 Mac，CI 须产出可安装演示与结果导出测试程序） | T7-RFC-01, T6-GPU-01 | implemented (untested on iPhone 真机)（Claude，PR #541，2026-12-31；不用人的部分在模拟器和 iPad Pro M4 上自检过；负责人在 iPad 上用手试过两次，第一次找出的 8 处已改（KI-2281 到 KI-2285 和几处小的），第二次说“都正常”；`docs/handoff/2026-12-30-ios.md`) |
| T7-MAC-01 | macOS 上缺的：不抢焦点的窗口、系统菜单栏、全局热键、从访达打开文件、全屏，给有 Mac 的人用的检查程序（`examples/device-test`）；拖放和剪贴板在 `T5-REF-01`，透明窗口和材质在 `T6-FX-09` | T5-PLAT-01 | implemented (untested on 真的 Mac)（Claude，PR #550，2027-01-02；都在 GitHub 的 macOS 26 虚拟机上自动跑过；检查程序 2027-01-02 交给负责人，等有 Mac mini 的人跑一次；`docs/handoff/2027-01-01-macos.md`） |
| T7-A11Y-01 | 非 Windows 平台无障碍桥接：macOS `NSAccessibility`、iOS `VoiceOver`、Android `TalkBack`（Linux `AT-SPI2` 延后 1.1，`17-gaps.md` #11） | T7-RFC-01, T7-AND-01, T7-IOS-01 | in progress (Claude，2026-12-30 起；RFC-0059 的 A、B、C 步：iOS、macOS，PR #541，`docs/handoff/2026-12-30-ios.md` §7；D 步 Android 和四个系统的表头，`docs/handoff/2026-12-31-android.md` §10；自动查过，未经真人听，单子在 `docs/validation/04-screen-readers.md`) |
| T7-WIN-01 | Windows ARM64 适配、NEON 实测、CI 接入与 SDK 打包 | T6-GPU-02 | implemented (untested on a real ARM64 computer)（Claude，2027-01-02，PR #551；GitHub 的 Windows 11 ARM64 虚拟机；Vulkan 只编过。`docs/handoff/2027-01-02-win-arm64.md`） |
| T7-COMPAT-01 | 低端设备兼容性探针、`tests/soak/` 长稳测试（`17-gaps.md` #25）、设备矩阵验证与匿名化报告归档 | T7-GPU-01, T7-AND-01, T7-IOS-01, T7-WIN-01, T6-VAL-01 | in progress（Claude，2027-01-02：`tests/soak/` 和低端的表 implemented，长稳在 GitHub 的 Windows ARM64、Mac、Linux 虚拟机上各跑过 4 分钟，没有更长的；设备矩阵和匿名报告 not started） |

## Phase R（1.0 发布：全范围冻结、安全审计、应用打包与上架、实机验收与 `v1.0.0`）

> 承接原 Phase 4S 移入的 `T4S-SEC-02`、`T4S-BRAND-01`、`T4S-VAL-01`、`T4S-REL-01`，并新增应用打包与上架支持任务 `TR-DIST-01`。

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| TR-ADR-01 | `ADR-0024`：1.0 最终稳定范围扩展与应用打包工具定案 | Phase 5–7 核心定型 | done（`docs/adr/0024-what-1.0-promises.md`，Accepted 2027-01-02，PR #551；照它冻结是 `TR-ABI-01`） |
| TR-ABI-01 | 全范围（含 Phase 5–7）API 冻结、ABI 基线刷新、**`pkg-config`（`.pc`）**、**macOS Release 与三桌面可复现 CI**、全平台 SDK（含 Prefab AAR / XCFramework+SPM）与合并发行版 | TR-ADR-01, T6-VAL-01, T7-COMPAT-01 | not started |
| TR-DOC-01 | 1.0 全量文档刷新（API 参考、教程、排障手册、**`SUPPORT.md`**、`.clang-format` 与 `CONTRIBUTING.md` 的 DCO 条款、`SKILL.md`、迁移指南、`feature-matrix.md`） | TR-ABI-01 | not started |
| TR-SEC-01 | 全范围解析器自审与全部 fuzz 目标（原 27 目标 + Phase 5–7 新增目标）G-07 长时 Fuzz 达标 | T6-S3D-01, T7-AND-01 | not started |
| TR-SEC-02 | 1.0 免费安全工具组合闭环与高危问题清零（原 `T4S-SEC-02`：G-07 长时 fuzz + Sanitizer + CodeQL + OpenSSF Scorecard + `SECURITY.md` + `T5-QA-01` Gemini 审查闭环；1.0 后申 OSS-Fuzz/OSTIF） | T5-SEC-01, T5-QA-01, TR-SEC-01 | not started |
| TR-BRAND-01 | 品牌资产收尾（`KI-006`/`KI-007`）、反向域名 `app-id` 与 Phase 5–7 新依赖声明核验（原 `T4S-BRAND-01`；`KI-001` 与既有法律终审已于 2026-12-14 完成） | T6-DEP-01, T7-AND-01 | not started |
| TR-DIST-01 | 四平台应用上架指南（带核验日期与官方出处，含 iOS `PrivacyInfo.xcprivacy`）、跨平台应用打包工具（含自测）与发布制品 GitHub Artifact Attestations | TR-ADR-01, TR-ABI-01, T7-AND-01, T7-IOS-01, T7-WIN-01 | not started |
| TR-VAL-01 | 负责人全量实机与硬件验收清单（原 `T4S-VAL-01` 10 项 + Phase 5–7 新增 5 项，共 15 项） | T6-VAL-01, T7-COMPAT-01 | `blocked (待 Phase 5–7 完成并由负责人执行实机验收)` |
| TR-REL-01 | 1.0 RC 冻结、全门禁复核、Artifact Attestations 验真与 `v1.0.0` 正式发布（原 `T4S-REL-01`） | TR-ABI-01, TR-DOC-01, TR-SEC-02, TR-BRAND-01, TR-DIST-01, TR-VAL-01 | not started |

## 生态对齐缺口（来源：`docs/status/parity/qt6.md`，已按 2026-12-21 Claude 审查定案）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T5-PAR-01 | Core 目录与文件信息、文件操作、路径与自然排序，Platform 常用文件夹与回收站（`RFC-0039` §4、§5、§8）；文件监听已由 `T5-OPUS-S` 完成 | — | done (CI)（1.0 · 核心 `Core`/`Platform` · Claude，2026-12-25；PR #475、#478、#479、#482、#491；macOS 运行 51796858348；未在 iOS 上测试；`docs/handoff/2026-12-24-T5-PAR-01-*.md`、`2026-12-25-T5-PAR-01-*.md`） |
| T5-PAR-02 | `Ext::Regex` 线性时间正则引擎（防灾难性回溯；`CodeEditor` 正则查找仍 1.x） | — | not started（不进 1.0，1.0 之后再做 · 可选 `Ext::Regex` 默认关 · 需要 ADR） |
| T5-PAR-03 | 公开 JSON 解析/序列化公共 API（整理 `core_json_internal`，沿用上限与 fuzz；`RFC-0039` §3） | — | done (CI)（1.0 · 核心 `Core` · Claude，PR #471，2026-12-24；macOS 运行 51796858348；`docs/handoff/2026-12-24-T5-PAR-03.md`） |
| T5-PAR-04 | 通用 URL 解析（RFC 3986）与 MIME 识别（扩展名 + 文件头嗅探；`RFC-0039` §6、§7） | — | done (CI)（1.0 · 核心 `Core` · Claude，PR #489，2026-12-25；macOS 运行 51796858348；`docs/handoff/2026-12-25-T5-PAR-01-url-mime.md`） |
| T5-PAR-05 | `Ext::Document` 可编辑富文本段落/格式文档模型（与 `T5-REF-10` 分页合并设计） | T5-UI-05 | not started（不进 1.0，1.0 之后再做 · 可选 `Ext::Document` 默认关 · 需要 RFC） |
| T5-PAR-06 | 系统打印对话框/分页（`Platform`）与 `Ext::Pdf` 矢量 PDF 写出（Tagged PDF/PDF/UA、`hb-subset`；SVG 导出 1.x） | — | not started（不进 1.0，1.0 之后再做 · 核心 `Platform` + 可选 `Ext::Pdf` 默认关 · 需要 RFC/ADR，候选 `libHaru`） |
| T5-PAR-07 | 日历与日期时间选择控件（自己的控件，不用系统对话框；`RFC-0041` §3～§7） | T5-UI-06 | done (CI)（1.0 · `Core`/`UI`/`Platform`/`App` · Claude，PR #494，2026-12-26；macOS 运行 51796858348；未在 iOS 上测试；`docs/handoff/2026-12-25-T5-PAR-07-dates.md`；推翻 phase5-7 §8） |
| T5-PAR-08 | 颜色与字体的选择控件（自己的控件，不用系统对话框；`RFC-0041` §8、§9） | T5-UI-05 | done (CI)（1.0 · `UI`/`Text` · Claude，PR #495，2026-12-26；macOS 运行 51796858348；未在 Android 真机、iOS 上测试；`docs/handoff/2026-12-25-T5-PAR-08-colors-fonts.md`；推翻 phase5-7 §8） |
| T5-PAR-09 | `Ext::PdfView` PDF 文档解析与页面渲染（ADR 对比 PDFium 与系统渲染器，说明 Linux） | — | not started（不进 1.0，有项目需要时再做 · 可选 `Ext::PdfView` 默认关 · 需要 ADR/RFC） |
| T5-PAR-10 | 按语言排序字符串（中文按拼音等），用系统的排序函数：曲库、文件列表、联系人共用；`RFC-0039` 的自然排序只按码位 | — | in progress (Claude, 2026-12-26)（1.0 · 核心 `Platform` · `RFC-0042` §7；写完，审查过，macOS CI 和 Android 真机上通过，未在 iOS 上测试；`docs/handoff/2026-12-26-T5-REF-07-hotkeys-collate.md`） |
| T6-PAR-01 | 路径运算（布尔/偏移/描边转路径/弧长）与 Oklab/OKLCH 色彩空间（`RFC-0029` 已 Accepted 范围与架构） | T6-R3D-02 | done：路径运算（布尔、偏移、描边转路径、化简、弧长）和 Oklab、OKLCH 就是 `T6-FX-01`、`T6-FX-02`（PR #386、#392、#397，`core/path_ops.h`、`core/color_ops.h`）（1.0 · `Core`） |
| T6-PAR-02 | 完整 Porter-Duff/扩展混合模式、虚线/修剪/渐变描边与网格/菱形/图案填充（`RFC-0029`） | T6-PAR-01 | implemented (untested on Android, iOS)：就是 `T6-FX-06`（PR #517、控件的 `edgeFade` PR #531）（1.0 · `Render2D`） |
| T6-PAR-03 | 图层滤镜链、内外阴影/发光缓存、颜色矩阵/色调/3D LUT、辉光、内置效果库与文字效果/装饰（`RFC-0029`） | T6-PAR-01 | done (CI)：滤镜链、阴影和发光、颜色矩阵、三维表是 `T6-FX-03`、`T6-FX-03b`，辉光是 `T6-FX-04a`，二十种内置效果和自己写的滤镜是 `T6-FX-04b`，装饰线和文字效果是 `T6-FX-07`（1.0 · `Render2D`/`Text`；帧反馈不进 1.0） |
| T6-PAR-04 | 背景滤镜、液态玻璃、透明交换链、平台窗口材质与减少透明偏好（`RFC-0029` + `RFC-0030`） | T6-PAR-03, T7-GPU-01 | implemented：Windows PR #539，macOS PR #550（未在真的 Mac 上测试），Linux 没有窗口材质（见 `T6-FX-09`）。背景滤镜、液态玻璃和控件 `GlassView` 是 `T6-FX-05`、`T6-FX-10`；透明交换链是 `RFC-0030`（1.0 · `Render2D`/`Platform`/`GPU`） |
| T6-PAR-05 | 2D 粒子、3D 图层透视、吸顶、FLIP/退场保留/共享元素/路径运动与减少动画修订（`RFC-0029`） | T6-PAR-03, T6-PAR-04 | done (CI)：粒子和倾斜的卡片是 `T6-FX-08`，入场、退场、移动、共享元素、行动画、吸顶是 `T6-FX-10`，减少动画按 `RFC-0046` §7；沿路径运动没有单独的属性，按 `lnv_path_measure_sample` 取点再写 `translateX`、`translateY`（1.0 · `Render2D`/`UI`/`Animation`） |
| T6-PAR-06 | 动图增量解码（GIF/APNG/动画 WebP）与静态图格式（WebP 解码 1.0；TIFF/BMP/ICO/TGA 可选；HEIF/AVIF 走系统解码） | — | done (CI)（随 `T6-FX-11` 做，`RFC-0049`；用到才链接，没有构建开关；TIFF/BMP/ICO/TGA 不做） |
| T6-PAR-07 | Studio 可视化效果节点编辑器（Qt Quick Effect Maker，`RFC-0029` OQ-6 #48） | T6-PAR-03 | not started（1.x · 可选 Studio 工具） |
| T6-PAR-08 | `Ext::Charts` 2D 图表（折线/柱状/面积/散点/实时滚动曲线；3D 图表 1.x） | T6-R3D-01 | not started（不进 1.0，1.0 之后再做 · 可选 `Ext::Charts` 默认关 · 需要 RFC） |
| T6-PAR-09 | `Lunivect::Ext::Lottie` 纯 C17 子集播放、离线编译与 `fuzz_lottie`（`RFC-0029` §9.4） | T6-PAR-02, T6-PAR-03 | not started（不进 1.0，1.0 之后再做 · 可选 `Ext::Lottie` 默认关 · 精确 API 随 `T6-FX-12` 文档 PR 定稿） |
| T6-PAR-10 | 通用动画状态机（Qt State Machine / QML States，`RFC-0029` OQ-5 #70） | T6-PAR-05 | done (CI)（PR #539），2026-12-29：`RFC-0058`（Accepted）四批：四个新属性、C 接口 `lunivect/ui_machine.h`、布局文件里的 `machine`、检查器和例子；例子 `examples/machine-demo`，负责人 2026-12-30 在 Windows 上看过，四样都正常，见 `docs/handoff/2026-12-29-big-visual.md` §16（1.0 · `UI`/`Layout`） |
| T6-PAR-11 | `Lunivect::Ext::Svg` 静态 SVG 子集导入与 `fuzz_svg`（XML 不用 `libxml2`，自研或 Expat） | T6-PAR-01 | done (CI)（PR #539），2026-12-29：`RFC-0056` 四批；离线工具 `svgc` 和 CMake 的 `lnv_add_svg`、运行时的 `Ext::Svg`（默认关）、控件里的图标和插图；`fuzz_svg`、`fuzz_drawing`；XML 自己写最小子集（`ADR-0023`）；见 `docs/handoff/2026-12-29-big-visual.md` §11（1.0） |
| T7-PAR-01 | `Ext::Net` HTTP(S)/WebSocket 客户端、TCP/UDP 与代理（走系统协议栈/动态 libcurl，不内置 TLS） | — | not started（不进 1.0，1.0 之后再做 · 可选 `Ext::Net` 默认关 · 需要 RFC + ADR） |
| T7-PAR-02 | `Ext::Capture` 摄像头/麦克风采集与屏幕录制（WGC/ScreenCaptureKit/PipeWire portal；HDR FP16 scRGB + BT.2390，Wayland 遮罩依赖 `wlr-layer-shell`） | T7-AND-01, T7-IOS-01 | not started（不进 1.0，有项目需要时再做 · 可选 `Ext::Capture` 默认关 · 需要 RFC） |
| T7-PAR-03 | 移动端传感器（加速度计、陀螺仪，供视差与全息效果） | T7-AND-01, T7-IOS-01 | not started（不进 1.0，有项目需要时再做 · 核心 `Platform` · 需要 RFC） |

## 参考应用能力缺口（来源：`docs/status/parity/reference-apps.md`，按覆盖类别数排序）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T5-REF-01 | （8/8）跨平台控件级拖放目标与延迟渲染剪贴板（补充 `T5-PAR-01` 文件监听） | T5-PLAT-01 | in progress (Claude, 2026-12-24；`RFC-0040` Accepted，按 2 → 3 → 4 → 1 → 5 → 6 → 7 → 8 → 9 做：2 窗口内拖动，3 `ListView`/`TableView` 重排，4 `TreeView`/`TabView`，1 Windows 延迟剪贴板，5 Windows 拖入与系统拖动，6 X11，7 Wayland，8 macOS，9 文字框。第 2 个 PR（#473）和第 3 个 PR（#492，`docs/handoff/2026-12-25-T5-REF-01-list-reorder.md`）已合并；第 4 个 PR（#498，`docs/handoff/2026-12-25-T5-REF-01-tree-tabs.md`）已合并；第 1 个 PR 加上第 5 个 PR 里 Windows 接收的一半（#502，`docs/handoff/2026-12-26-T5-REF-01-lazy-clipboard.md`）已合并；第 5 个 PR 的后一半（Windows 上交给系统，#509，`docs/handoff/2026-12-26-T5-REF-01-drag-to-system.md`）已合并；第 9 个 PR（文字框，#514，`docs/handoff/2026-12-26-T5-REF-01-text-drag.md`）已合并。第 8 个（macOS，Claude，2027-01-01，`docs/handoff/2027-01-01-macos.md` §3）implemented，在 GitHub 的 macOS 26 虚拟机上用例通过，未在真的 Mac 上测试。第 6、7 个（X11、Wayland，Neon 写，第 25、26、28 批，PR #550、#551）implemented，在 GitHub 的 Xvfb、Weston 和自带的假合成器上通过，未在真的桌面上测试) |
| T5-REF-02 | （8/8）优先级分层作业系统（抢占调度）与可取消异步文件 I/O 封装 | — | not started（不进 1.0，有项目需要时再做 · 核心 `Core` · 需要 RFC） |
| T5-REF-03 | （8/8）加载动态库的小接口（原 `T5-REF-04` 里通用的部分）、辅助进程与 IPC（启动工作进程、管道 + 共享内存、崩溃检测；各系统沙箱 AppContainer/seccomp/sandbox-exec 1.x） | — | not started（不进 1.0，有项目需要时再做 · 核心 `Core`/`Platform` · 需要 RFC） |
| T5-REF-04 | （8/8）稳定插件 C ABI 与 UI 注入点（核心）+ 可选 `Ext::Script`（QuickJS-NG 优先，WAMR 1.x） | — | not started（不进 1.0，有项目需要时再做 · 核心 C ABI + 可选 `Ext::Script` 默认关 · 需要 RFC + ADR） |
| T5-REF-05 | （6/8）文档级 CoW 增量状态树与 WAL 自动崩溃恢复（归领域/应用层） | — | not started（不进 1.0 · 应用层按需） |
| T6-REF-01 | （5/8）色彩管理（ICC、Display P3、HDR 输出，含 Wayland `color-management-v1`/Windows scRGB 80 nits/FP16 vs 10-bit PQ；CMYK 软打样 1.x） | T6-PAR-01 | in progress (Claude)：Windows 上 implemented（2026-12-29，`RFC-0055` 第 1–5 批：画布、跟着屏幕的窗口、图片、视频、界面和布局；在真的广色域屏、HDR 屏上未测试）；第 6 批的 Metal（macOS、iOS）implemented（2026-12-31，iPad Pro M4 上自检过，样子没有人看过，见 `docs/handoff/2026-12-30-ios.md` §9），Android implemented（PR #546）；Wayland implemented（PR #551，只对着替身测过，没有支持 `color-management-v1` 的桌面）；CMYK 软打样 1.x（1.0 · 核心；见 `docs/handoff/2026-12-29-big-visual.md` §5–§10） |
| T6-REF-02 | （5/8）内部 Render Graph（瞬态纹理复用与通道切分；公开 API 与异步计算 1.x） | T6-GPU-02 | done（1.0 · `Render2D` 内部实现；临时纹理复用原来就有，“互不相等的通道合着画”2026-12-31 实现并在两台安卓和 iPad 上量过；“相邻的逐像素步骤并进一个着色器”架构师定 1.0 不做，见 `docs/decisions/2026-12-31-passes-together.md`；这台电脑上的数字由架构师量） |
| T7-REF-01 | （4/8）跨平台专业手写笔管线与低延迟墨迹（压感/倾斜/旋转/悬停/预测点、四平台 + Wayland `tablet-v2`、Android 前缓冲 + `MotionPredictor`） | T7-TOUCH-01 | not started（不进 1.0，有项目需要时再做 · 核心 `Platform` · 扩展 `RFC-0018`/`0025`，需要 RFC） |
| T6-REF-03 | （4/8）`Render2D` 超大画布分块（Tiled）图像原语（按需解码上传、多级金字塔、驻留管理） | T6-PAR-03 | not started（不进 1.0，有项目需要时再做 · 核心 `Render2D` · 需要 RFC） |
| T5-REF-06 | （4/8）实时协同编辑（CRDT/OT，如 `y-crdt`） | — | not started（不进 1.0 · 应用/生态层） |
| T5-REF-07 | （4/8）全局热键、托盘图标点击事件（`RFC-0042`）；嵌入第三方原生子窗口不进 1.0 | T5-PLAT-01 | in progress (Claude, 2026-12-26)（1.0 · 核心 `Platform` · `RFC-0042`；全局热键在 Windows、X11、macOS 上写完，审查过，负责人 2026-12-26 在真实的 Windows 桌面上试过，`docs/handoff/2026-12-26-T5-REF-07-hotkeys-collate.md`；Wayland 的热键和托盘点击不进 1.0，有软件要用时再做，见 `docs/decisions/2026-12-26-remove-bpm-and-code-buffer.md`） |
| T7-REF-02 | （3/8）`Ext::Midi` MIDI 1.0/2.0/UMP I/O（OSC 与其他 HID 1.x） | — | not started（不进 1.0，有项目需要时再做 · 可选 `Ext::Midi` 默认关 · 需要 RFC） |
| T5-REF-08 | （2/8）`Ext::System` 进程列表/性能计数器、外壳图标/缩略图、系统右键菜单与提权辅助（向资源管理器提供我方扩展 1.x） | T5-PLAT-01 | not started（不进 1.0，有项目需要时再做 · 可选 `Ext::System` 默认关 · 需要 RFC） |
| T5-REF-09 | （2/8）`Ext::PluginHost` 音频插件宿主（CLAP/VST3[3.8+ MIT]/AU，延迟补偿、子进程扫描缓存、无无障碍树兜底滑块；LV2 1.x） | T5-REF-03, T5-REF-07 | not started（不进 1.0，有项目需要时再做 · 可选 `Ext::PluginHost` 默认关 · 需要 RFC + ADR） |
| T5-REF-10 | （2/8）`Ext::Document` 分页排版（表格、浮动图文绕排、脚注；数学公式 1.x） | T5-PAR-05 | not started（不进 1.0，有项目需要时再做 · 可选 `Ext::Document` 默认关 · 需要 RFC） |
| T5-REF-11 | （DR 补充）限定根目录的写入与安全解压（路径中间各段也不能经链接逃出）+ `LnvFileView` 外部截断防护（`SIGBUS`/`EXCEPTION_IN_PAGE_ERROR`）核查；单个路径的防替换归 `RFC-0039` | T5-PAR-01 | not started（不进 1.0，有项目需要时再做 · 核心 `Core`/`Platform` · 需要 RFC / 核查 KI） |
| T5-REF-12 | 文字在开头、中间省略（路径、文件名），两端对齐，`Text` 可以选中复制（`RFC-0045` §2、§3、§5）；自然数字排序已并入 `T5-PAR-01`（`RFC-0039` §5.3）；Unicode 规范化（NFC/NFD）不进 1.0，见 `docs/decisions/2026-12-26-remove-bpm-and-code-buffer.md` | — | done (CI)（1.0 · `Text`/`UI` · Neon 写、Claude 审，2026-12-28，`RFC-0045` §2–§5 全部落地并关闭 `KI-392`/`KI-393`，见 `docs/handoff/2026-12-28-T5-REF-12-text-motion-binding.md`） |
| T5-REF-13 | （DR 补充）核查项：Wayland `wp_fractional_scale_v1`（SDL3）、`Text` 彩色 emoji COLRv1、GLES3 Reversed-Z `EXT_clip_control` 能力位与 Adreno 650 验证、自定义标题栏 `HTMAXBUTTON`/`DWMWA_USE_IMMERSIVE_DARK_MODE` | — | implemented（untested on Adreno 650；2027-01-02 逐项核查：SDL3 3.4.22 已接 `wp_fractional_scale_v1` + `wp_viewporter`，修正 `lnv_sdl_coords_per_dip_` 在 Wayland 奇数宽度分数缩放下的坐标漂移并补 `conformance.platform.wayland_transfer.fractional_scale`；COLRv1 已实现于 `src/text/color_glyph.c` 与 `text_engine.c:597`；GLES3 已探测 `GL_EXT_clip_control`/`GL_ARB_clip_control` 并暴露 `LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE` 供 `Render3D` 反向 Z 使用；`HTMAXBUTTON` 位于 `src/platform/backend_sdl3.c:1449/1458/1502`，`DWMWA_USE_IMMERSIVE_DARK_MODE` 位于 SDL3 `WIN_UpdateDarkModeForHWND` 与 `src/platform/window_material_win32.c:18,79`） |
| T5-REF-14 | （DR 补充）Apple 音频工作线程接入 Audio Workgroup（`os_workgroup_join`，防能效核爆音）与 Media 音画同步预算（ITU-R BT.1359） | — | not started（不进 1.0，有软件要用时再做，见 `docs/decisions/2026-12-26-remove-bpm-and-code-buffer.md`） |
