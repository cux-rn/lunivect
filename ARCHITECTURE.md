# Lunivect 架构总览

> 状态：2026-12-01 Phase 0 起草；2026-12-21 修正状态行（`main` 截至 PR #372）：D3D12 后端（ADR-0019，`done (CI)`）与 GLES 3.0 / 桌面 GL 3.3 兼容后端（ADR-0020，`in progress`）已在 `main`，Render3D / Scene3D 与 `Lunivect::Ext::ModelImport`（ADR-0022）已 `done (CI)`。本文是入口与摘要，细节以 `docs/` 下各文档为准，逐项状态见 `docs/status/feature-matrix.md`。

## 1. 一页纸结论

| 问题 | 结论 | 详见 |
|---|---|---|
| 总体路线 | 自有接口 + 分阶段替换的后端（路线 C），否决"SDL3 全家桶"与"全部自研起步" | `docs/architecture/03-architecture-options.md` |
| 语言 | 自有代码 C17（可作 C++17 编译），C ABI；后端可用 C++/ObjC | ADR-0002 |
| 图形 | 自研 RHI；D3D11 + Vulkan 首批，Metal 第二批，D3D12 于 Phase 6 实现（ADR-0019），GLES 3.0 / GL 3.3 兼容后端于 Phase 7 实现中（ADR-0020）；不用 SDL_GPU（无法导入宿主设备，已核验） | `docs/rendering/01-rhi.md`、ADR-0003、ADR-0019、ADR-0020 |
| 平台 | 自有 Platform API；桌面初期 SDL3 后端，Embedded 用 host 后端，Android 自研（GameActivity） | `docs/architecture/10-platform.md`、ADR-0004 |
| 双形态 | Standalone（App 模块）与 Embedded（宿主驱动）共享全部上层代码；无可变全局状态 | `docs/architecture/05-context-and-embedding.md`、ADR-0007 |
| 文本 | FreeType + HarfBuzz + SheenBidi + libunibreak；系统 API 只用于字体发现/回退 | `docs/text/01-text-system.md`、ADR-0005 |
| UI | 保留模式为主 + 即时 Canvas；属性系统、样式（简化选择器）、两遍布局、路由事件、虚拟化、语义树 | `docs/ui/01-ui-object-model.md` |
| 布局语言 | Lua 表构造器严格子集，不执行代码；无损 CST；`.lnvl`（建议替代 `.lvl`） | `docs/layout/`、ADR-0006 |
| Studio | 文本是唯一真相；设计器操作 = 最小文本补丁；共享撤销历史；同一渲染器预览 | `docs/studio/` |
| 时间 | 显式时钟域与映射（主机/音频/内容/显示/模拟），动画按预测呈现时间采样 | `docs/multimedia/01-time-and-clocks.md` |
| 音频 | miniaudio 设备层 + 实时安全混音图；BitPerfect/Standard/LowLatency/Creative 互斥模式 | `docs/multimedia/02-audio.md` |
| 媒体 | 平台媒体框架默认，FFmpeg 可选且仅动态链接 | `docs/multimedia/03-media.md`、ADR-0008 |

## 2. 模块拓扑

```mermaid
graph BT
  core[Core]
  image[Image] --> core
  platform[Platform] --> core
  gpu[GPU / RHI] --> core
  text[Text] --> core
  anim[Animation] --> core
  audio[Audio] --> core
  r2d[Render2D] --> gpu
  r2d -.-> text
  ui[UI] --> r2d
  ui --> text
  ui --> anim
  layout[Layout] --> ui
  app[App] --> platform
  app --> ui
  media[Media] --> audio
  media --> gpu
  game2d[Game2D] --> r2d
  game2d --> anim
  r3d[Render3D] --> gpu
  scene3d[Scene3D] --> r3d
  inspect[Inspect] --> ui
  ext[Extensions] --> ui
```

关键边界：**GPU 与 UI 都不依赖 Platform**（Embedded 的前提）；Text 不依赖 GPU；Audio 不依赖任何图形模块；Layout 的 syntax 层只依赖 Core。完整说明见 `docs/architecture/04-modules.md`。

## 3. 运行时形态

```
Standalone:  App ──► Platform(SDL3/Win32/Android) ──► 窗口/事件
              │
              └──► UI ──► Render2D ──► GPU(D3D11/Vulkan/Metal) ──► 交换链

Embedded:    宿主循环 ──推送 LnvEvent──► UI ──► Render2D ──► GPU(导入宿主设备) ──► 宿主的渲染目标
             （不创建窗口、不接管循环、不创建线程、不销毁宿主资源）
```

## 4. 横切规范（所有模块必须遵守）

- 内存与生命周期：`docs/architecture/07-memory-and-lifetime.md`
- 线程：`docs/architecture/08-threading.md`
- 帧调度：`docs/architecture/09-frame-scheduling.md`
- C API 约定：`docs/api/01-c-api-conventions.md`
- 安全：`docs/security/01-threat-model.md`
- 性能预算与基准：`docs/performance/`

## 5. 当前不确定性

P0 级 PoC 已执行或由 Phase 1–3 的实现回答（少数子项仍未做，见 `TASKS.md` Phase 0b 表）；ADR-0003（图形后端顺序）、0004（平台层）、0005（文本栈）、0006（布局语言/扩展名）、0008（媒体）、0009（许可证）、0010（品牌派生色）均已 Accepted（依据与日期见各 ADR 状态行）。风险登记见 `docs/architecture/15-risks.md`。
