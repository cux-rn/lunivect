# 项目状态

> 更新：2026-12-03 · 更新者：Claude

| 项 | 状态 |
|---|---|
| 当前阶段 | Phase 1：Core、GPU 公共层、D3D11 与 Vulkan 后端、着色器工具（DXBC/SPIR-V/MSL）、Golden、Vulkan 依赖（PR #1–#8） |
| 仓库 | <https://github.com/cux-rn/lunivect>（私有；名称/商标核验前不公开） |
| 框架代码 | Core 模块；GPU 公共层 + D3D11 后端 + Vulkan 后端（独立设备与嵌入宿主设备）。详见 `docs/status/feature-matrix.md`；其余模块 not started |
| 本机验证 | Windows x64：MSVC Debug/ASan、clang-cl 24/24，Release 26/26（含链接 `lunivect.dll` 的 Golden）；D3D11 在 WARP 与 RTX 4070 上，Vulkan 在 lavapipe 与 RTX 4070 上（验证层含同步验证零消息），Golden 两个后端一致。Android：小米 14 Pro（Adreno 750，NDK r30）上 Release 24/24、Debug 22/22，Golden 与 lavapipe 参考图一致（T1-AND-01，分支上） |
| CI | Windows × 4（含 D3D11/WARP、Vulkan/lavapipe、两个后端的 Golden、Windows 生成物比对，比对时会安装锁定版本的 DXC/SPIRV-Cross）、Linux × 4（Vulkan/lavapipe 与 Golden，普通构建开验证层）、fuzz、仓库检查（含自测与 spirv-val）、Android 交叉编译；macOS 上编译 MSL（只在着色器相关路径变化时运行）；PR #1–#8 全绿 |
| PoC | 全部 not started（计划见 `docs/poc/01-poc-plan.md`） |
| 许可证 | MIT（ADR-0009 Accepted） |
| 名称可用性 | 未核验（BRAND.md §9） |

## 阻塞项
1. 测试硬件：非 NVIDIA Windows 设备、（可选）Mac；Android 自托管设备 runner（设备测试目前只在开发机上跑，KI-010）。
2. PR 需要一位非作者审查者（AGENTS.md §3）；PR #1 由负责人豁免后合并（DECISIONS.md 2026-12-02），已合并代码仍欢迎事后审查。

## 下一步
- T1-AND-01（Android 无头构建）的 PR 在 CI 全绿后由 merge-on-green 合并。
- 依赖已满足、可以开工：T1-IMG-01、T1-AMAL-01（单个动态库已就绪）、T1-DOC-01、T1-BRAND-01。PLAT-01 需要先入库 SDL3，APP-01 依赖 PLAT-01。
- SDL3 与文本栈入库：PLAT-01、Text 开工前进行，需负责人确认下载。
- D3D11 设备丢失恢复与纹理导入。
- Neon：Phase 0b PoC（T0-POC-1 起）。
- Core 剩余：SIMD 数学、`LnvEvent`（随 Platform）、macOS 大小写检查与线程优先级。
