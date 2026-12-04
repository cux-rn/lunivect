# 项目状态

> 更新：2026-12-04 · 更新者：Claude

| 项 | 状态 |
|---|---|
| 当前阶段 | **Phase 1（地基）的任务全部已实现**；交接给后续开发者做 Phase 2。各项的验证范围与例外见 `docs/status/feature-matrix.md` 与下方"Phase 1 DoD" |
| 仓库 | <https://github.com/cux-rn/lunivect>（私有；名称/商标核验前不公开） |
| 模块 | Core、GPU（RHI 公共层 + D3D11 + Vulkan，嵌入与设备恢复）、Platform（SDL3 + host）、Image（PNG/JPEG，Wuffs）、App（主循环与帧调度）。Render2D、Text、UI、Layout、Animation、Audio、Media 等 not started |
| 工具 | shaderc（DXBC/SPIR-V/MSL）、Golden、依赖清单与校验（`tools/deps`）、合并发行版（`tools/amalgamate`）、仓库守卫（9 项检查，含 `NOT_IMPLEMENTED` 登记）、API 参考生成、图标导出（`tools/brand`）、基准框架（`tools/bench`）、Android 设备运行器、CI 全绿自动合并 |
| 示例 | `examples/hello-quad`、`examples/embed-d3d11`、`examples/embed-vulkan` |
| CI | Windows × 4、Linux × 4（含 X11/Wayland 一致性测试）、Android 交叉编译、fuzz 冒烟、仓库检查（含各工具自测、spirv-val、图标导出）、macOS 上编译 MSL（只在着色器变化时）；打 `merge-on-green` 标签的 PR 全绿后自动合并 |
| 本机验证 | Windows x64 四种配置；RTX 4070 与 WARP、lavapipe；小米 14 Pro（Android，设备测试不在 CI，KI-010） |
| PoC | 由 Phase 1 实现回答的已补记（`docs/poc/results/phase0b-answered-by-phase1.md`）；文本栈、布局、彩色 Emoji、音频、媒体与 PoC-3 剩余部分交接 |
| 许可证 | MIT（ADR-0009）；第三方依赖见 `THIRD_PARTY_NOTICES.txt` |
| 名称可用性 | 未核验（BRAND.md §9，KI-001） |

## Phase 1 DoD（`docs/tasks/phase1-taskbook.md`）逐项

| 条目 | 状态 |
|---|---|
| 全部任务验收通过，CI 全绿 | 是，除 T1-DEP-01 的文本栈依赖（负责人决定推迟到 Text 开工前，交接）；其余 Phase 1 任务都已合并且 CI 全绿（最后一个是 PR #21） |
| hello-quad 在 Windows（D3D11、Vulkan）与 Linux（Vulkan）运行；embed 示例通过状态契约测试 | 是（CI；本机另在 RTX 4070 上） |
| ASan/UBSan/TSan 零报告；fuzz 冒烟通过 | 是（CI 的 Linux sanitizer 任务与 fuzz 任务） |
| 基准报告：R1 + 至少一台非 NVIDIA 设备 | **部分**：开发机（RTX 4070）报告在 `reports/`：体积 1.69 MB、框架内存增量 4.38 MiB 在预算内，热启动 489 ms 超出 150 ms 预算，基线本身 374 ms（KI-030）；没有非 NVIDIA 设备，PresentMon/ETW 因无管理员权限未测量（KI-029）。**需要负责人确认例外**或提供设备 |
| feature-matrix 与代码一致；HANDOFF 更新；KNOWN_ISSUES 如实 | 是（`NOT_IMPLEMENTED` 登记由 CI 核对） |
| 负责人体验验收（DPI、尺寸调整、多窗口） | **待负责人**：运行 `hello-quad --windows 2`，拖动边框、在不同 DPI 的显示器间拖动、空格切换按需模式（KI-026） |

## 阻塞项与需要负责人的事
1. 非 NVIDIA 测试设备（或确认 DoD 例外）；可选 Mac。
2. 基准的 PresentMon/ETW 数据：账户加入"Performance Log Users"组或用管理员终端运行。
3. 热启动预算（≤ 150 ms）在开发机上连不含 Lunivect 的基线都达不到（KI-030）：先分解时间，再决定预算是否调整。
4. 文本栈依赖（FreeType、HarfBuzz、SheenBidi、libunibreak）入库前需负责人确认下载（DECISIONS 2026-12-03）。
5. 架构文档的非作者复核（T0-REVIEW）还没有做。PR 的审查已有安排：Claude 或 GPT/Codex 审查并打标签（AGENTS.md §3，DECISIONS 2026-12-04）。

## 给接手者的起点
- 先读 `HANDOFF.md` 顶部的"Phase 1 交接"一节，再读 `AGENTS.md`、`TASKS.md`。
- Phase 2 的第一批（ROADMAP）：Render2D、Text（先做 PoC-T1）、Animation、Metal 后端；Platform 的 PoC-3 剩余部分（输入法、标题栏）决定是否加 Win32 原生后端。
