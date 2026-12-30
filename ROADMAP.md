# Lunivect 路线图

> 状态：进行中（当前 **Phase 5–7 并行推进**：Phase 6 主体 `done (CI)`，`T6-VAL-01` 写完、只在 Windows 上测过；Phase 5 与 Phase 7 `in progress`；Phase R 任务均 `not started`，仅发布检查脚本与 CHANGELOG 生成器等准备部分已完成（`T4S-REL-01 (prep)`，PR #214）；1.0 在 Phase 5–7 完成后的 Phase R 发布；Phase 1–4S 全部开发任务已合并 `main` 且 CI 全绿，这一段更新到 2026-12-29，逐项状态以 `TASKS.md` 为准）
> 阶段编号沿用任务书 §31；按真实依赖做了以下调整（理由见 `docs/architecture/00-requirements-review.md`）：
> - Linux/Vulkan 提前到 Phase 1，Metal 提前到 Phase 2（尽早验证可移植性）；
> - Opus 需要的控件（虚拟化列表、菜单、对话框、TabView、SplitView）放在 Phase 3；原先为 Studio 前移的 TreeView、PropertyGrid、DockSpace、CodeEditor 随 Studio 改为独立项目，回到 Phase 5（2026-12-06）；
> - 安全工具（fuzz、sanitizer）从 Phase 1 开始，而不是 Phase 8；
> - 在 Phase 4 之后插入"1.0 稳定化"（Phase 4S），把 Phase 8 中针对 1.0 范围模块的工作提前，Media/3D/移动端作为 1.x（负责人 2026-12-10 决定，R-01，见 `DECISIONS.md`）；
> - **1.0 范围扩大（负责人 2026-12-14 决定，见 `DECISIONS.md`）**：1.0 不再按 Phase 4S 原范围发布。专业控件（Phase 5）、3D 与 D3D12（Phase 6）、移动端与 OpenGL ES 3 兼容后端（Phase 7）完成后，统一进入 1.0 发布阶段（Phase R）。Phase 4S 已完成的稳定化工作保留。

## 总览

| 阶段 | 内容 | 版本 | 关键退出条件 |
|---|---|---|---|
| Phase 0 | 品牌、总体架构、规范、依赖评估、PoC 规划 | — | 本节 DoD |
| Phase 0b | P0 级 PoC 执行 | — | ADR-0003/0004/0005/0006 转为 Accepted 或修订 |
| Phase 1 | Core、Image、Platform（SDL3+Host）、GPU（D3D11+Vulkan）、App 最小版、CI、基准框架、合并发行版雏形、Android 无头构建 | 0.1 | 任务书 DoD |
| Phase 2 | Render2D、Text、Animation（基础）、UI 核心与基础控件、Metal 后端、元数据管线、Gallery v1、Android 窗口 PoC | 0.2 | 见下 |
| Phase 3 | **Opus 路线**（2026-12-06 调整）：Audio（播放、Hi-Fi 直通、变速变调）、Media 的音频部分（解码与元数据）、Opus 所需控件（虚拟化列表、菜单、对话框、TabView、SplitView）、Layout v1 冻结、`layoutc`、`.lnvlb`、热重载；Opus 开始迁移 | 0.3 | 见下 |
| Phase 4 | Animation 时间线、Windows 无障碍（UIA）、LSP、背景视频（Media 的视频部分）、Game2D、Lunivect Rhythm；Opus 迁移准备（**开发任务已全部完成，CI 全绿；实机验收归 `T4S-VAL-01`**） | 0.4 | 见下 |
| Phase 4S | 稳定化：现有模块 API/ABI 冻结与 ABI 门禁、文档、SDK、macOS 升 Tier 1、G-07 长时 fuzz（`docs/tasks/phase4s-taskbook.md`，PR #173；**开发任务已全部 `done (CI)`**）。发布相关任务（`T4S-REL-01`、`T4S-SEC-02`、`T4S-BRAND-01`、`T4S-VAL-01`）移到 Phase R | — | 不单独发布 |
| **Phase 5（当前）** | 专业控件、桌面平台集成、工作台基础设施、检查器（`T5-PLAT-01`、`T5-UI-06`/`08`、`T5-WB-01`～`05` 已 `done (CI)`；`T5-UI-05`/`07`、`T5-REF-01` `in progress`；Binary Viewer 不做） | 0.5 | 见下 |
| 独立项目 | **Lunivect Studio**（可视化设计器）：不在框架的关键路径上，也不在 1.0 范围；框架只保证它需要的架构（元数据、Layout 格式、原生预览用的同一套渲染与布局） | — | Layout v1 冻结之后开工 |
| **Phase 6（当前）** | GPU 扩展（深度/模板、MSAA、计算着色器、间接绘制等，以 RFC 为准）、**D3D12 后端**（2026-12-14 起确定实现）、Render3D、Scene3D、Viewport3D（控件、基准和例子 `examples/model-viewer` 是 `T6-VAL-01`，`implemented (untested on macOS, Android, iOS)`，其余 `done (CI)`；单独的 Model Viewer 不做） | 0.6 | 见下 |
| **Phase 7（当前）** | 移动端完整适配（Android/iOS）、**OpenGL ES 3.0 兼容后端**（与桌面 OpenGL 3.3 共用，2026-12-14 新增）、Windows ARM64、低端设备兼容性测试（`T7-GPU-01`、`T7-AND-01` `in progress`，其余 `not started`） | 0.7 | 见下 |
| **Phase R** | 1.0 发布：1.0 范围（含 Phase 5–7）全部模块 API/ABI 冻结、全量长时 fuzz、第三方安全审计、许可证与商标、负责人实机验收、发布 | **1.0** | 见下 |
| Phase 8 | 剩余模块稳定、语言绑定（C++/Rust/Zig/Python/Lua）、网页平台评估（WebGL 2 / WebGPU）、长期维护机制 | 1.0 之后 | — |

Phase 5–7 的顺序：Phase 6 的 GPU 扩展与 D3D12 先开工（已完成）；Phase 5 的控件属于不同模块，可以并行；Phase 7 的 GLES 后端在 GPU 扩展 RFC 定案后开工（已开工）。具体任务拆分见 `docs/tasks/phase5-7-taskbook.md`（v0.2，PR #217/#225）与 `TASKS.md`。

## Phase 0 DoD

- [x] 品牌规范与 13 个 SVG 资产（已在 16/24/32 px 渲染检查）
- [x] 30 项 Phase 0 交付物文档（索引：`docs/README.md`）
- [x] ADR 0001–0010 初稿
- [x] 负责人对需求审查中 ⚠ 条目作出决定（2026-12-01：全部采纳架构师建议，见 DECISIONS.md）
- [ ] P0 级 PoC 完成（Phase 0b），相关 ADR 转 Accepted
- [ ] 至少一位非作者复核者（GPT/Codex 或人类）复核架构文档并在 `DECISIONS.md` 记录复核意见

## Phase 2 DoD
- Render2D Golden 测试全覆盖（Render2D 文档 §12）；Text 测试集（Text 文档 §9）通过；Phase 2 控件清单全部完成并有 Gallery 页面；
- D3D11、Vulkan、Metal 三后端 Golden 一致；
- 元数据 → Schema/文档/注册表生成管线在 CI 中运行；`SKILL.md`、`llms.txt` v0 由元数据生成；
- 性能：Gallery 在 R2 设备达到 B-R2D-UI、B-START、B-MEM、B-IDLE 预算，或偏差已由负责人确认；
- 负责人体验验收 Gallery。

## Phase 3 DoD
- 音频文档 §10 的验收项（含 BITPERFECT 测试与变速变调）；Media 的音频解码与元数据解析完成且 fuzz 通过；
- Opus 的核心播放路径跑在 Lunivect 上：曲库列表（2 万首，虚拟化）、播放控制、波形与频谱；`docs/validation/01-reference-apps.md` §3 中的 Hi-Fi、变速变调、曲库、可视化四项达标；
- `.lnvl` v1 文法冻结（`specs/layout.ebnf` 标记 Normative）；`layoutc`、二进制格式规范与加载器完成且 fuzz 通过；热重载可用；
- AI 评测集建立并给出首轮结果。

## Phase 4 DoD（开发任务全部 `done (CI)`，2026-12-13；实机项转入 `T4S-VAL-01`）
- [x] Game2D 核心模块（`T4-G2D-01`）、Lunivect Rhythm（`T4-VAL-02`）、Animation 时间线（`T4-ANIM-02`）、独立 Raw Input（`T4-PLAT-04`）、LSP `lnvl-ls`（`T4-LSP-01`，`B-LSP-INC` P95 4.1 ms ≤ 20 ms）、Media 视频/字幕/`VideoView`/四平台解码（`T4-MED-02/03/04`）、Windows UIA 无障碍桥（`T4-A11Y-01`）、Opus 迁移仓库内验证（`T4-VAL-03`）与 Phase 4 基准（`T4-BENCH-04`）全部合并至 `main` 且 CI 全绿；
- [ ] 待负责人实机验收项（共 10 项，涵盖 Phase 2–4 遗留：Gallery 30 分钟含输入法、R2 设备性能、BITPERFECT 硬件回环、变速变调听感、`player-demo` 体验、Narrator/NVDA、1 小时视频硬解、Rhythm 240 Hz、Opus 72 小时长稳、Android/macOS 真机视频硬解；明细见 `PROJECT_STATUS.md` 与 `TASKS.md`）。

## Phase 5–7 DoD
见各模块文档、Phase 5–7 任务书与 `docs/validation/01-reference-apps.md` 中对应验证项目的验收指标。

## Phase R（1.0 发布）DoD
Phase 4S 不单独发布，已完成的部分计入本节。
- 1.0 范围模块（`specs/1.0-stable-scope.md` 原范围，加上 Phase 5–7 新增模块）全部 `Stable`；ABI 检查进入 CI 门禁；
- 全部 fuzz 目标（含 Phase 5–7 新增的解析器，例如 3D 模型导入）满足 G-07 长时 fuzz 标准；
- 安全审查按免费工具组合完成（长时 fuzz、sanitizer、CodeQL、OpenSSF Scorecard、`SECURITY.md` 报告渠道，见 `DECISIONS.md` 2026-12-14），高危问题清零；许可证审计完成，ADR-0009 Accepted，`LICENSE` 与 `TRADEMARK.md` 发布；
- 名称/商标核验完成（BRAND.md §9）；
- Windows x64、Linux x64、macOS arm64 均为 Tier 1；Windows ARM64、Android arm64、iOS arm64 的支持级别由 Phase 7 任务书确定；SDK 与合并发行版按发布方案产出，可复现构建通过；
- 文档：API 参考、教程、`SKILL.md`、迁移指南齐备。

## 原则
- 同一时间活跃开发的模块不超过 3 个。
- 阶段超期 50% 时由负责人裁剪范围，**不降低 DoD**。
- 1.0 的范围由负责人决定（2026-12-14 扩大到 Phase 5–7）。仍按阶段交付，每个阶段单独满足 DoD，不为赶 1.0 降低 DoD。
