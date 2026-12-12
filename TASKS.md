# 任务看板

> 任务规格在 `docs/tasks/phase1-taskbook.md`（Phase 0b、1）、`docs/tasks/phase2-taskbook.md`（Phase 2）、`docs/tasks/phase3-taskbook.md`（Phase 3）与 `docs/tasks/phase4-taskbook.md`（Phase 4，v1.0 已审定）。本文件只记录状态。状态值：`not started` / `in progress (<名字>, 日期)` / `review` / `done (PR)` / `blocked (原因)`。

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
| T3-AUD-02 | Audio DSP 节点、KISS FFT、波形金字塔与 BPM | AUD-01 | done（PR #115，CI）；变速变调盲听 `blocked (待负责人验收)` |
| T3-MED-01 | Media 音频解码（Layer 1–3）、元数据解析与 Feeder | RFC-0013, AUD-01 | done（PR #117，CI） |
| T3-UI-03 | `ListView` 虚拟化与 `SplitView`（`LNV_WIDGETS_EXTENDED`） | RFC-0014 | done（PR #107，CI） |
| T3-UI-04 | `Menu`/`ContextMenu`、`Dialog`、`TabView` 与 Gallery 页 | UI-03 | done（PR #110，CI） |
| T3-LAY-01 | Layout v1 词法/语法/绿红 CST/增量解析/格式化 | RFC-0015 | done（PR #116，CI） |
| T3-LAY-02 | Layout v1 语义、绑定字节码、`.lnvlb` 与 `layoutc` | LAY-01 | done（PR #118、#121，CI；KI-053 10k 行解析已降至 16.87 ms 并结项） |
| T3-LAY-03 | Layout v1 运行时加载器、绑定 VM 与差量热重载 | LAY-02, UI-04 | done（PR #119，CI） |
| T3-VAL-01 | `apps/player-demo` 与 Phase 3 基准套件（`T3-BENCH-03`） | AUD-02, MED-01, UI-04, LAY-03 | done（PR #120，CI）；`player-demo` 体验验收 `blocked (待负责人验收)` |
| T3-AI-02 | `SKILL.md` v1 与 30 任务 AI 评测集 | LAY-03, AUD-02 | done（PR #122、#129，CI；外部付费多模型额度待负责人决定） |

### Phase 3 待负责人验收项

| 项 | 状态 | 说明 |
|---|---|---|
| `BITPERFECT` 硬件回采 | `blocked (待负责人验收)` | SPDIF / USB 硬件环回 16/24-bit 逐样本校验（`02-audio.md` §10） |
| 变速变调盲听 | `blocked (待负责人验收)` | 0.5×–2.0× 独立变速与 ±12 半音变调音质评估（`01-reference-apps.md` §3） |
| `player-demo` 体验验收 | `blocked (待负责人验收)` | 2 万首曲库、波形/频谱、信号链展示与播放控制实机体验（`apps/player-demo/`） |
| Opus 迁移 | `blocked (待负责人验收)` | Opus 为负责人独立项目（`DECISIONS.md` R-18），待负责人决定仓库位置与迁移方式 |

## Phase 4（Animation 时间线、Windows UIA、LSP、背景视频、Game2D、Lunivect Rhythm、Opus 迁移完成）

> 规格与执行顺序见 `docs/tasks/phase4-taskbook.md`（v1.0 已审定，2026-12-10；**R-01 已定案（PR #145）**：Phase 4 之后插入 Phase 4S 1.0 稳定化，Phase 4 主要开发完成后起草 `docs/tasks/phase4s-taskbook.md`）。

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
| T4-RFC-05 | `RFC-0020`：Game2D 核心模块公共 API 与 `specs/lnvpak-format.md` | T4-ADR-02, T4-RFC-03 | done（PR #137，Accepted 2026-12-10；#146 `seek`/`map`/`const` 修订已通过待合并） |
| T4-ANIM-02 | Animation 时间线（Storyboard 多轨道编排与标记事件） | T4-RFC-01 | done（PR #132，CI） |
| T4-A11Y-01 | Windows 无障碍桥（UI Automation Provider）与语义树完善 | T4-RFC-02 | implemented (PR 1 #150 + PR 2 #152 已合入；PR 3 Windows UIA 全控件模式/文本单位/150% DPI/客户端自动化待审；NVDA 人工听读待负责人) |
| T4-LSP-01 | Layout v1 语言服务器 `lnvl-ls`（LSP） | T4-ADR-02 | done（PR #139、#141，CI；`B-LSP-INC` ≤ 20 ms 归 `T4-BENCH-04`） |
| T4-PLAT-04 | 独立 Raw Input / HID 精确输入时间戳后端 | T4-POC-01, T4-RFC-03 | review（PR #138，已通过待合并） |
| T4-MED-02 | Windows 视频解码（MF + D3D11 零拷贝/软解回退）与 `LnvMediaPlayer` 核心 | T4-ADR-01, T4-RFC-04 | implemented (untested on Linux/macOS/Android; PR 1 #153 已合入 + PR 2 #154 + PR 3 `LnvMediaPlayer` 待审) |
| T4-MED-03 | 字幕解析（SRT/WebVTT）与 `VideoView` 控件 | T4-MED-02 | implemented (untested on Linux/macOS/Android; PR 1 #157 SRT/WebVTT + PR 2 `VideoView`/`media_ui.h`/Golden 待审) |
| T4-MED-04 | macOS、Android 与 Linux 视频解码路径 | T4-MED-02 | in progress (Neon, 2026-12-10; Android/macOS 真机硬件解码 `manual`) |
| T4-G2D-01 | Game2D 核心模块（固定步长、输入映射、Sprite、Camera2D、TileMap、粒子、碰撞、`.lnvpak`） | T4-ADR-02, T4-RFC-05, T4-RFC-03 | in progress（Neon, 2026-12-10；PR 1–3 #143/#147/#148 已合并，PR 4/4 #149 待审） |
| T4-VAL-02 | Lunivect Rhythm 原创 4K 下落式音游验证应用与谱面编辑器 | T4-G2D-01, T4-ANIM-02, T4-PLAT-04 | implemented (CI 自动化就绪；240 Hz 实机/1h 游玩/外测校准 blocked (待负责人实机验收)) |
| T4-VAL-03 | Opus 迁移收尾（背景视频、Storyboard、osu! 只读导入与 72h 长稳） | T4-MED-02, T4-MED-03, T4-MED-04, T4-ANIM-02, T4-A11Y-01 | implemented (untested on Linux/macOS; 仓库内背景视频/Storyboard/osu! 只读导入/fuzz/10k 帧长稳就绪；72h 实机长稳与外部 Opus 仓库迁移 blocked (待负责人验收/决定)) |
| T4-BENCH-04 | Phase 4 性能与长稳基准套件（`B-LSP-INC`/`B-G2D-RHYTHM`/`B-MEDIA-VIDEO`） | T4-LSP-01, T4-MED-02, T4-VAL-02 | implemented (untested on Linux/macOS; Release 报告待审；硬件真机/72h 长稳待负责人) |
