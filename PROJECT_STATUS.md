# 项目状态

> 更新：2026-12-02 · 更新者：Claude

| 项 | 状态 |
|---|---|
| 当前阶段 | Phase 1：Core 地基第一版已合并（PR #1）；**Core 第二批**（任务执行器、实时事件环、诊断计数器、内存映射、守卫检查补全、Android 预设）在 PR #2（分支 `claude/t1-core-jobs`） |
| 仓库 | <https://github.com/cux-rn/lunivect>（私有；名称/商标核验前不公开） |
| 框架代码 | Core 模块：已实现的部分见 `docs/status/feature-matrix.md`；其余模块 not started |
| 本机验证 | Windows x64：MSVC Debug/Release/ASan、clang-cl，16/16 CTest 通过；Android arm64 交叉编译（NDK r27）通过 |
| CI | Windows × 4、Linux × 4、fuzz、仓库检查（含自测）、Android 交叉编译；PR #1 全绿，PR #2 结果见 PR |
| PoC | 全部 not started（计划见 `docs/poc/01-poc-plan.md`） |
| 许可证 | MIT（ADR-0009 Accepted） |
| 名称可用性 | 未核验（BRAND.md §9） |

## 阻塞项
1. 测试硬件：非 NVIDIA Windows 设备、Android 真机、（可选）Mac。
2. PR 需要一位非作者审查者（AGENTS.md §3）；PR #1 由负责人豁免后合并（DECISIONS.md 2026-12-02），已合并代码仍欢迎事后审查。

## 下一步
- PR #2 CI 全绿后由负责人决定合并。
- Neon：Phase 0b PoC（T0-POC-1 起）。
- Core 剩余：SIMD 数学、`LnvEvent`/`LnvNativeSurface`（随 Platform/GPU）、macOS 大小写检查与线程优先级、Android 设备上运行测试。
