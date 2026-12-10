# Lunivect 路线图

> 状态：Phase 0 草案 · 2026-12-01
> 阶段编号沿用任务书 §31；按真实依赖做了以下调整（理由见 `docs/architecture/00-requirements-review.md`）：
> - Linux/Vulkan 提前到 Phase 1，Metal 提前到 Phase 2（尽早验证可移植性）；
> - Opus 需要的控件（虚拟化列表、菜单、对话框、TabView、SplitView）放在 Phase 3；原先为 Studio 前移的 TreeView、PropertyGrid、DockSpace、CodeEditor 随 Studio 改为独立项目，回到 Phase 5（2026-12-06）；
> - 安全工具（fuzz、sanitizer）从 Phase 1 开始，而不是 Phase 8；
> - 在 Phase 4 之后插入"1.0 稳定化"（Phase 4S），把 Phase 8 中针对 1.0 范围模块的工作提前，Media/3D/移动端作为 1.x（负责人 2026-12-10 决定，R-01，见 `DECISIONS.md`）。

## 总览

| 阶段 | 内容 | 版本 | 关键退出条件 |
|---|---|---|---|
| **Phase 0** | 品牌、总体架构、规范、依赖评估、PoC 规划 | — | 本节 DoD |
| Phase 0b | P0 级 PoC 执行 | — | ADR-0003/0004/0005/0006 转为 Accepted 或修订 |
| Phase 1 | Core、Image、Platform（SDL3+Host）、GPU（D3D11+Vulkan）、App 最小版、CI、基准框架、合并发行版雏形、Android 无头构建 | 0.1 | 任务书 DoD |
| Phase 2 | Render2D、Text、Animation（基础）、UI 核心与基础控件、Metal 后端、元数据管线、Gallery v1、Android 窗口 PoC | 0.2 | 见下 |
| Phase 3 | **Opus 路线**（2026-12-06 调整）：Audio（播放、Hi-Fi 直通、变速变调）、Media 的音频部分（解码与元数据）、Opus 所需控件（虚拟化列表、菜单、对话框、TabView、SplitView）、Layout v1 冻结、`layoutc`、`.lnvlb`、热重载；Opus 开始迁移 | 0.3 | 见下 |
| Phase 4 | Animation 时间线、Windows 无障碍（UIA）、LSP、背景视频（Media 的视频部分）、Game2D、Lunivect Rhythm；Opus 迁移完成 | 0.4 | 见下 |
| Phase 4S | 1.0 稳定化：1.0 范围模块 API/ABI 冻结、文档、安全审计、SDK、macOS 升 Tier 1 | **1.0** | 见下 |
| Phase 5 | 专业控件、Binary Viewer | 1.1 | 见下 |
| 独立项目 | **Lunivect Studio**（可视化设计器）：不在框架的关键路径上；框架只保证它需要的架构（元数据、Layout 格式、原生预览用的同一套渲染与布局） | — | Layout v1 冻结之后开工 |
| Phase 6 | Render3D、Scene3D、Viewport3D、Model Viewer；D3D12 决策 | 1.2 | 见下 |
| Phase 7 | 移动端完整适配（Android/iOS）、Windows ARM64、兼容性测试 | 1.3 | 见下 |
| Phase 8 | 剩余模块稳定、语言绑定（C++/Rust/Zig/Python/Lua）、长期维护机制 | 持续 | — |

## Phase 0 DoD（当前阶段）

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

## Phase 4 DoD
- Game2D 文档 §5 的验收项；Lunivect Rhythm 可玩并通过验收；
- Gallery 全部控件可被讲述人/NVDA 操作；
- Opus 迁移完成：01-reference-apps §3 全部验收项（含背景视频、osu! 导入、72 小时长稳）。

## Phase 4S（1.0）DoD
- 1.0 范围模块全部 `Stable`；ABI 检查进入 CI 门禁；
- 第三方安全审计完成，高危问题清零；许可证审计完成，ADR-0009 Accepted，`LICENSE` 与 `TRADEMARK.md` 发布；
- 名称/商标核验完成（BRAND.md §9）；
- Windows x64、Linux x64、macOS arm64 均为 Tier 1；SDK 与合并发行版按发布方案产出，可复现构建通过；
- 文档：API 参考、教程、`SKILL.md`、迁移指南齐备。

## Phase 5–7 DoD
见各模块文档与 `docs/validation/01-reference-apps.md` 中对应验证项目的验收指标。

## 原则
- 同一时间活跃开发的模块不超过 3 个。
- 阶段超期 50% 时由负责人裁剪范围，**不降低 DoD**。
- 不把所有功能塞进第一版。
