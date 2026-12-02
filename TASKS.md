# 任务看板

> 任务规格在 `docs/tasks/phase1-taskbook.md`。本文件只记录状态。状态值：`not started` / `in progress (<名字>, 日期)` / `review` / `done (PR)` / `blocked (原因)`。

## Phase 0（架构，Claude）

| ID | 任务 | 状态 |
|---|---|---|
| T0-ARCH | Phase 0 设计文档与品牌资产 | done（2026-12-01，待复核） |
| T0-REVIEW | 非作者复核架构文档（GPT/Codex 或人类） | not started |
| T0-OWNER | 负责人决定 ⚠ 条目（见 DECISIONS.md） | not started |

## Phase 0b（PoC，Neon）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T0-POC-1 | 工具链基线 | — | not started |
| T0-POC-2 | 图形后端对比 + 着色器工具链 | T0-POC-1 | not started |
| T0-POC-3 | SDL3 vs Win32 | T0-POC-1 | not started |
| T0-POC-4 | 嵌入状态契约 | T0-POC-2 | not started |
| T0-POC-5 | 体积与内存基线 | T0-POC-1 | not started |
| T0-POC-T1 | 文本栈集成 | T0-POC-1 | not started |
| T0-POC-L | 布局解析器原型 | T0-POC-1 | not started |

## Phase 1（Foundation，Neon）

| ID | 任务 | 依赖 | 状态 |
|---|---|---|---|
| T1-INFRA-01 | 仓库与构建骨架 | T0-POC-1 | review（Claude；PR #1 已合并；Android 预设在 PR #2） |
| T1-INFRA-02 | 架构守卫检查 | INFRA-01 | review（Claude，PR #2：8 项检查 + 违规自测） |
| T1-DEP-01 | 第三方依赖入库与清单 | INFRA-01 | not started |
| T1-CORE-01 | 基础类型与错误 | INFRA-01 | done（PR #1，CI；非作者复核按负责人决定豁免，见 HANDOFF） |
| T1-CORE-02 | 分配器与句柄 | CORE-01 | done（PR #1，CI） |
| T1-CORE-03 | 容器与字符串 | CORE-02 | done（PR #1，CI） |
| T1-CORE-04 | 数学 | CORE-01 | in progress（标量部分 done，PR #1；SIMD 版本 not started） |
| T1-CORE-05 | 日志与诊断 | CORE-03 | review（Claude，PR #2：实时事件环、诊断计数器；对象调试名随 GPU-01/UI 实现） |
| T1-CORE-06 | 线程与任务 | CORE-03 | review（Claude，PR #2：信号量、优先级提示、CPU 信息、任务执行器） |
| T1-CORE-07 | 时钟 | CORE-04 | done（PR #1，CI） |
| T1-CORE-08 | 文件系统 | CORE-03 | review（Claude，PR #2：内存映射、res:// 大小写严格） |
| T1-CORE-09 | Context | CORE-02,05,06 | review（PR #1 部分 done；PR #2 加入执行器与描述结构按 size 演进） |
| T1-IMG-01 | 图片解码模块 | CORE-02,08 | not started |
| T1-PLAT-01 | 平台 SPI 与 SDL3 后端 | CORE-09, DEP-01 | not started |
| T1-PLAT-02 | 平台一致性测试 | PLAT-01 | not started |
| T1-GPU-01 | RHI 公共层 | CORE-09 | not started |
| T1-GPU-02 | D3D11 后端 | GPU-01, GPU-04 | not started |
| T1-GPU-03 | Vulkan 后端 | GPU-01, GPU-04 | not started |
| T1-GPU-04 | 着色器工具 shaderc | DEP-01 | not started |
| T1-GPU-05 | Golden 测试框架 | GPU-02 或 GPU-03 | not started |
| T1-APP-01 | App 模块最小版 + 示例 | PLAT-01, GPU-02, GPU-03 | not started |
| T1-BENCH-01 | 基准框架 | APP-01 | not started |
| T1-AMAL-01 | 合并发行版生成器 | CORE-*, GPU-01 | not started |
| T1-AND-01 | Android 无头构建 | GPU-03 | not started |
| T1-BRAND-01 | 图标导出 | INFRA-01 | not started |
| T1-DOC-01 | 功能矩阵与 API 参考骨架 | CORE-01 | not started |
