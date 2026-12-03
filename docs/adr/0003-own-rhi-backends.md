# ADR-0003: 自研 RHI；首批后端 D3D11 + Vulkan，其次 Metal，D3D12 待定

- 状态：**Accepted**（2026-12-04，依据 Phase 1 实现；D3D12 对比待 Phase 6 前，见文末）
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

**Phase 1 的结论（2026-12-04，详见 `docs/poc/results/phase0b-answered-by-phase1.md`）**：由正式实现代替最小后端 PoC 回答了大部分问题。
- **D3D11 与 Vulkan 后端都已实现**（T1-GPU-02/03），共用同一组渲染测试与 Golden 场景，两者结果一致；D3D11 还实现了设备丢失后恢复（RFC-0001）。
- **嵌入状态契约（PoC-4）已满足**：
  - D3D11 的 `gpu.d3d11.embed_state` 逐项读取宿主管线状态，前后零差异，`examples/embed-d3d11` 每帧核对；
  - Vulkan 录制到宿主命令缓冲（`gpu.vulkan.embed_vulkan`、`examples/embed-vulkan`），验证层零消息。
- **着色器链路**：FXC→DXBC、DXC→SPIR-V、SPIRV-Cross→MSL 已实现，生成物入库并由 CI 校验；MSL 只经 Metal 编译器编译，没有在 Metal 设备上运行（KI-019）。
- **没有做的**：与 D3D12 的帧时间/延迟对比、PresentMon 显示延迟测量（开发机无管理员权限，KI-029）、非 NVIDIA 设备。所以"D3D11 延迟明显劣势则改选 D3D12"这条推翻条件**没有被检验**。
- 状态改为 **Accepted**：两个首批后端与嵌入契约都已按本决策交付；D3D12 仍按原决策在 Phase 6 前决定，届时补做上述对比。

## 修订
- 2026-12-04：Proposed → Accepted（依据上一节）；D3D12 对比转为 Phase 6 前的待办。
