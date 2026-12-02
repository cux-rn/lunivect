# 项目状态

> 更新：2026-12-02 · 更新者：Claude

| 项 | 状态 |
|---|---|
| 当前阶段 | Phase 1：Core 已完成并合并（PR #1、#2）；**GPU RHI 公共层**（T1-GPU-01）在 PR #3（分支 `claude/T1-GPU-01-rhi-common`） |
| 仓库 | <https://github.com/cux-rn/lunivect>（私有；名称/商标核验前不公开） |
| 框架代码 | Core 模块；GPU 公共层（没有真实后端）。详见 `docs/status/feature-matrix.md`；其余模块 not started |
| 本机验证 | Windows x64：MSVC Debug/Release/ASan、clang-cl，18/18 CTest 通过；Android arm64 交叉编译（NDK r27）通过 |
| CI | Windows × 4、Linux × 4、fuzz、仓库检查（含自测）、Android 交叉编译；PR #1、#2 全绿，PR #3 结果见 PR |
| PoC | 全部 not started（计划见 `docs/poc/01-poc-plan.md`） |
| 许可证 | MIT（ADR-0009 Accepted） |
| 名称可用性 | 未核验（BRAND.md §9） |

## 阻塞项
1. 测试硬件：非 NVIDIA Windows 设备、Android 真机、（可选）Mac。
2. PR 需要一位非作者审查者（AGENTS.md §3）；PR #1 由负责人豁免后合并（DECISIONS.md 2026-12-02），已合并代码仍欢迎事后审查。

## 下一步
- PR #3（GPU 公共层）CI 全绿后由负责人决定合并。
- GPU-02（D3D11）/GPU-03（Vulkan）：在 SPI 上实现真实后端；需要 T1-DEP-01（volk、VMA 入库）与 GPU-04（着色器工具）。
- Neon：Phase 0b PoC（T0-POC-1 起）。
- Core 剩余：SIMD 数学、`LnvEvent`（随 Platform）、macOS 大小写检查与线程优先级、Android 设备上运行测试。
