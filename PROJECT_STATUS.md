# 项目状态

> 更新：2026-12-04 · 更新者：Claude

| 项 | 状态 |
|---|---|
| 当前阶段 | **Phase 1（地基）已完成**（例外见下方"Phase 1 DoD"）。**Phase 2** 的任务书已签发：`docs/tasks/phase2-taskbook.md`，Neon（Gemini）主要开发，Claude 或 GPT/Codex 审查；技术方向由 Claude 决定（DECISIONS 2026-12-04） |
| 仓库 | <https://github.com/cux-rn/lunivect>（负责人 2026-12-04 决定公开；名称核查未发现冲突，商标数据库未查成，KI-001） |
| 模块 | Core、GPU（RHI 公共层 + D3D11 + Vulkan，嵌入与设备恢复）、Platform（SDL3 + host）、Image（PNG/JPEG，Wuffs）、App（主循环与帧调度）。Render2D、Text、UI、Layout、Animation、Audio、Media 等 not started（Text 用的 FreeType、HarfBuzz、SheenBidi、libunibreak 已入库，T2-DEP-01） |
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
| 全部任务验收通过，CI 全绿 | 是；T1-DEP-01 的文本栈依赖推迟到 Phase 2，并入 T2-DEP-01（负责人 2026-12-04 确认下载）；其余 Phase 1 任务都已合并且 CI 全绿（最后一个是 PR #21） |
| hello-quad 在 Windows（D3D11、Vulkan）与 Linux（Vulkan）运行；embed 示例通过状态契约测试 | 是（CI；本机另在 RTX 4070 上） |
| ASan/UBSan/TSan 零报告；fuzz 冒烟通过 | 是（CI 的 Linux sanitizer 任务与 fuzz 任务） |
| 基准报告：R1 + 至少一台非 NVIDIA 设备 | **部分**：开发机（RTX 4070）报告在 `reports/`：体积 1.69 MB、框架内存增量 4.38 MiB 在预算内，热启动 489 ms 超出 150 ms 预算，基线本身 374 ms（KI-030）；没有非 NVIDIA 设备，PresentMon/ETW 因无管理员权限未测量（KI-029）。**例外已确认**（Claude 按负责人授权，DECISIONS 2026-12-04）；R2 设备到位后补测，热启动预算由 T2-BENCH-02 的分解数据决定 |
| feature-matrix 与代码一致；HANDOFF 更新；KNOWN_ISSUES 如实 | 是（`NOT_IMPLEMENTED` 登记由 CI 核对） |
| 负责人体验验收（DPI、尺寸调整、多窗口） | 并入 Phase 2 的 Gallery 体验验收（DECISIONS 2026-12-04）；`hello-quad --windows 2` 仍可随时试（KI-026） |

## 需要负责人的事（技术决定由 Claude 作出，见 DECISIONS 2026-12-04）
1. **把仓库改为公开（KI-032）**：Actions 额度用完，CI 与自动合并从 2026-12-04 起不运行。负责人已决定公开；名称核查与隐私清理已做（DECISIONS 2026-12-04），剩下在 GitHub 的仓库 Settings → General → Danger Zone → Change visibility 改为 Public。
2. R2 级 Windows 设备（Intel Iris Xe 或 AMD 780M）：Phase 2 性能预算的主要考核等级（RK-04）；Mac 可选（Metal 以 CI 为准）。
3. 确认下载 GameActivity：阻塞 T2-AND-02。
4. 可选：基准的 PresentMon/ETW 数据，需要账户加入"Performance Log Users"组或管理员终端（KI-029）。
5. Phase 2 末的 Gallery 体验验收。

架构文档的非作者复核（T0-REVIEW）还没有做，可由 GPT/Codex 承担。

## 给接手者的起点
- 先读 `HANDOFF.md` 顶部的"Phase 1 交接"一节，再读 `AGENTS.md`、`docs/tasks/phase2-taskbook.md`、`TASKS.md`。
- 第一批（任务书 §2）：Neon 做 T2-GPU-01 与 T2-POC-T1（T2-DEP-01 由 Claude 做了，见 HANDOFF）；Claude 写 T2-RFC-01、T2-RFC-04、T2-RFC-03；GPT/Codex 可做 T2-MTL-01 或 T2-POC-3。
