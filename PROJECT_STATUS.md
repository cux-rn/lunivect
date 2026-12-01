# 项目状态

> 更新：2026-12-01 · 更新者：Claude

| 项 | 状态 |
|---|---|
| 当前阶段 | Phase 0 文档完成；**Phase 1 Core 地基第一版**在 PR 中（分支 `claude/t1-core-foundation`） |
| 仓库 | <https://github.com/cux-rn/lunivect>（私有；名称/商标核验前不公开） |
| 框架代码 | Core 模块：已实现的部分见 `docs/status/feature-matrix.md`；其余模块 not started |
| 本机验证 | Windows x64：MSVC Debug/Release/ASan、clang-cl，13/13 CTest 通过 |
| CI | 已配置（Windows × 4、Linux × 4、fuzz、仓库检查）；首次运行结果见 PR |
| PoC | 全部 not started（计划见 `docs/poc/01-poc-plan.md`） |
| 许可证 | MIT（ADR-0009 Accepted） |
| 名称可用性 | 未核验（BRAND.md §9） |

## 阻塞项
1. 测试硬件：非 NVIDIA Windows 设备、Android 真机、（可选）Mac。
2. PR 需要一位非作者审查者（AGENTS.md §3）。

## 下一步
- 合并 Core 地基 PR（CI 绿 + 审查）。
- Neon：Phase 0b PoC（T0-POC-1 起）。
