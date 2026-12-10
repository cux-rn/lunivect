# 项目状态

> 更新：2026-12-10 · 更新者：Neon（只记录 `main` 已合并事实；待合 PR 与人工验收项单独标注）

| 项 | 状态 |
|---|---|
| 当前阶段 | **Phase 1、Phase 2、Phase 3 核心开发任务均已合并至 `main` 且 CI 全绿**（含 `KI-053` PR #121、`T3-AI-02` PR #122/#129）。人工/硬件验收项标记为 `blocked (待负责人验收)`。**Phase 4 任务书已审定（v1.0，PR #123）**并持续推进：`PoC-8`/`PoC-9`（#124/#125）、`ADR-0008`/`ADR-0017`（#127/#133）、`RFC-0016`/`0017`/`0020`（#126/#128/#137）、`T4-ANIM-02`（#132）、`T4-LSP-01`（#139/#141）、Core `lnv_crc32c`+`.lnvpak`+`seek`（#143/#147）及 `Game2D` 核心模块（#148）已合入 `main`。**R-01 已定案（PR #145，2026-12-10）**：Phase 4 之后插入 **Phase 4S（1.0 稳定化）**，Phase 4 主要开发完成后起草 `docs/tasks/phase4s-taskbook.md` |
| 仓库 | <https://github.com/cux-rn/lunivect>，2026-12-04 起公开（负责人决定）；外部贡献者的 fork PR 运行工作流需要批准，也不自动合并 |
| 已合并模块 | **Core**（含 Castagnoli `lnv_crc32c`、`LnvFileSystem::seek` 与 `.lnvpak` v1 读取/打包器 #143/#147）、**Image**（Wuffs PNG/JPEG）、**Platform**（SDL3 + Host + Windows 自定义标题栏子类）、**GPU**（RHI 公共层 + D3D11 + Vulkan + Metal，含嵌入、设备丢失恢复、2D 纹理数组、GPU 计时）、**Render2D**（图元/路径/裁剪/图层/自定义着色器/灰度与彩色字形）、**Text**（FreeType + HarfBuzz `hb-ot` + SheenBidi + libunibreak，含 COLRv1/COLRv0/CBDT/sbix 彩色字形）、**Animation**（缓动/解析弹簧/OKLab/关键帧/多时钟驱动 + Storyboard 时间线 #132）、**UI**（核心 + Phase 2 14 个基础控件 + Phase 3 `ListView`/`SplitView`/`Menu`/`Dialog`/`TabView`）、**App**（承载 UI 与自定义标题栏）、**Audio**（miniaudio 低层 + SpeexDSP 1.2.1 + Signalsmith Stretch 1.4.0 + KISS FFT 131.2.0；4 模式/`BITPERFECT`/EQ/限幅/变速变调/频谱/波形/BPM）、**Media**（Layer 1 `dr_libs` + Layer 2 `xiph` 仅解码器 + Layer 3 平台框架 + 自研只读元数据 + `LnvMediaAudioFeeder`，关闭时零链接）、**Layout v1**（`Lunivect::LayoutSyntax` Core-only 词法/语法/语义/绑定字节码/`.lnvlb` + `layoutc` + `lnvl-ls` LSP #139/#141 + `Lunivect::Layout` 运行时加载器与差量热重载）、**Game2D**（核心模块 #148；三后端 Golden/集成与零链接守卫在 #149）。Windows UIA 无障碍（PR 1 在 #150）、Raw Input 精确时间戳（#138 待合并）、Media 视频部分、Lunivect Rhythm、Render3D 等进行中或 `not started` |
| 工具 | `tools/shaderc`（DXBC/SPIR-V/MSL + Render2D 自定义着色器）、`tools/metagen`（控件表/Schema/文档/`SKILL.md`/`llms.txt`）、`tools/layoutc`（`check`/`build`/`fmt`）、Golden 框架（D3D11/Vulkan/Metal 三后端）、`tools/deps`、`tools/amalgamate`、`tools/checks/check_repo.py`（含 `NOT_IMPLEMENTED` 登记与冲突标记守卫）、`tools/docs/api_reference.py`、`tools/brand/export.py`、`tools/bench`（含 Phase 1–3 基准套件与 Linux 采集）、Android 设备运行器、CI 全绿自动合并 |
| 应用与示例 | `apps/gallery`（Gallery v1）、`apps/player-demo`（2 万首合成曲库 + 波形/FFT + Audio/Media/Layout 验证播放器）、`examples/hello-quad`、`examples/embed-d3d11`、`examples/embed-vulkan`、`examples/hello-ui`、`examples/embed-ui`、`examples/layout-demo` |
| CI | Windows × 4（MSVC Debug/Release/ASan、clang-cl Debug）、Linux × 4（GCC Release、Clang Debug 含 X11/Wayland 与 Lua 5.4/5.5.1 正例校验、ASan+UBSan、TSan）、macOS（`macos-clang-debug`，Metal）、Android arm64 交叉编译（NDK r30 + `shared.exports`）、libFuzzer 60 s 冒烟（含 Image/Text/UI/Render2D/Media/Layout 目标）、Repository checks；打 `merge-on-green` 标签的 PR 全绿后自动合并 |
| 许可证 | MIT（ADR-0009）；第三方依赖清单与声明见 `third_party/MANIFEST.json` 与 `THIRD_PARTY_NOTICES.txt` |
| 名称可用性 | 网络、GitHub、域名、包仓库未发现冲突；商标数据库未查成，注册商标前需正式检索（BRAND.md §9，KI-001） |

## Phase 3 DoD（`docs/tasks/phase3-taskbook.md`）逐项

| 条目 | 状态 | 说明 |
|---|---|---|
| Audio 核心与 DSP（`02-audio.md` §10）：实时安全零违规、100 次设备插拔、变速时钟误差 < 10 ms、离线 `BITPERFECT` | `done (CI)`（PR #114、#115） | 硬件 `BITPERFECT` 回采与变速变调盲听为 `blocked (待负责人验收)` |
| Media 音频解码（Layer 1–3）、元数据解析、9 项 libFuzzer 60 s 冒烟与 `LNV_ENABLE_MEDIA=OFF` 零链接 | `done (CI)`（PR #117） | Windows/Linux/macOS 三桌面零链接与反证门禁已接入 CI |
| Phase 3 五类扩展控件（`ListView`、`SplitView`、`Menu`/`ContextMenu`、`Dialog`、`TabView`）+ Gallery 页 + 三后端 Golden + 100 万行虚拟列表 | `done (CI)`（PR #107、#110） | `B-LIST-1M` 已合入基准报告（PR #120） |
| Layout v1 文法冻结（`specs/layout.ebnf` Normative）、`layoutc`、`.lnvlb` 规范与加载器、热重载与 fuzz | `done (CI)`（PR #116、#118、#119、#121） | KI-053（10k 行解析 16.87 ms ≤ 20 ms）、LNVL4004 与 `.lnvlb` 结构校验收尾已随 PR #121 合入 `main` |
| 仓库内播放器验证应用 `apps/player-demo` 与 Phase 3 基准套件（`B-LIST-1M`/`B-LAYOUT-PARSE`/`B-AUDIO-DSP`） | `done (CI)`（PR #120） | D3D11/Vulkan/Metal 三后端 Golden 与功能/冒烟测试全绿；`player-demo` 体验验收与 Opus 独立项目迁移为 `blocked (待负责人验收)` |
| `SKILL.md` v1 与 30 任务 AI 评测集（`T3-AI-02`） | `done (CI)`（PR #122、#129） | 已合并至 `main`（agy 隔离首轮与 Claude Code 首轮 29/30 均已入库）；外部付费多模型清单与额度待负责人决定 |

## 需要负责人的事（`blocked (待负责人验收)`）

1. **Phase 3 验收项**：
   - `BITPERFECT` 硬件回采（SPDIF / USB 硬件环回校验 16/24-bit 逐样本一致）；
   - 0.5×–2.0× 变速与 ±12 半音变调盲听评估；
   - `apps/player-demo` 交互与播放体验验收；
   - Opus 独立项目的仓库位置与迁移启动决定（`DECISIONS.md` R-18）。
2. **Phase 2 遗留人工/硬件项**：
   - Gallery 30 分钟交互体验验收（含真机中/日/韩 IME 复核，KI-025）；
   - R2 级参考设备性能核对（Intel Iris Xe / AMD 780M，RK-04）；可选 PresentMon/ETW 测量（KI-029）。
3. **其他待负责人决定项**：
   - 架构文档非作者复核（`T0-REVIEW`）与 AI 评测集付费多模型额度（注：**R-01 已定案为插入 Phase 4S**，PR #145）。

## 给接手者的起点
- 先读 `HANDOFF.md` 顶部最新汇总与 `docs/handoff/` 最新条目，再读 `AGENTS.md`、`TASKS.md` 与 `docs/tasks/phase4-taskbook.md`（v1.0 已审定）。
- Phase 4 当前进行中：#149（`T4-G2D-01` 收尾）、#150（`T4-A11Y-01` PR 1）、#135 合并后启动 `T4-MED-02`；Phase 4 主要开发任务完成后起草 `docs/tasks/phase4s-taskbook.md`（R-01，PR #145）。
