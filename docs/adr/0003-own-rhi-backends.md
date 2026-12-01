# ADR-0003: 自研 RHI；首批后端 D3D11 + Vulkan，其次 Metal，D3D12 待定

- 状态：**Proposed**（PoC-2 后转 Accepted 或修订）
- 日期：2026-12-01
- 提出：Claude

## 背景
需要一个服务 2D/3D/视频/计算的渲染抽象，并且必须支持 Embedded 模式——导入宿主已有的设备、命令缓冲与渲染目标（补充要求 §5–7）。

## 决策
1. Lunivect 自研 RHI（抽象层级同 SDL_GPU/WebGPU/QRhi；后端自动跟踪资源状态；核心特性集限制在 WebGPU 可表达范围）。
2. 后端顺序：**D3D11（Windows 首个）+ Vulkan（Phase 1 同步）** → Metal（Phase 2）→ D3D12（Phase 6 前按需求与 PoC 决定）。
3. 每个后端必须支持外部设备/资源导入，并有状态契约测试。
4. 不做 OpenGL 后端（1.0 前）。

## 备选方案
| 方案 | 为何未选 |
|---|---|
| SDL_GPU 作为 RHI | 已核验：无外部设备导入属性、无 D3D11 后端（SDL 3.4 文档） |
| D3D12 作为 Windows 首个后端 | 复杂度与 TDR 风险更高，对 2D GUI 收益有限；若 PoC-2 显示 D3D11 延迟明显劣势则改选 |
| 只做 Vulkan（Windows 也用 Vulkan，macOS 用 MoltenVK） | Windows 部分旧核显 Vulkan 驱动质量参差；D3D11 宿主无法嵌入；macOS 需原生 Metal 才是一等公民 |
| bgfx / Dawn / wgpu-native | 嵌入外部设备支持与体积/构建复杂度不满足；且任务书要求渲染抽象自主实现 |

## 后果
- 着色器需要 FXC（DXBC，仅 Windows）+ DXC/SPIRV-Cross 双链路；生成物入库。
- 两个后端从第一天起约束抽象不偏向 D3D11 的隐式模型。

## 验证
PoC-2（帧时间、延迟、复杂度、着色器链路）；PoC-4（嵌入状态契约）。推翻条件见 `docs/architecture/03-architecture-options.md` §5。
