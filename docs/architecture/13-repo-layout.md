# 13 · 工程目录结构

> 状态：Phase 0 草案 · 2026-12-01
> 在任务书 §29 参考结构基础上按实际依赖调整。调整点在 §2 说明。

## 1. 目录树

```text
lunivect/
├── include/
│   ├── lunivect.h                    # 伞形头文件：按 lunivect_config 包含已启用模块
│   └── lunivect/
│       ├── core.h  image.h  platform.h  gpu.h  text.h  render2d.h  animation.h
│       ├── ui.h  layout.h  app.h  audio.h  media.h  game2d.h  render3d.h  scene3d.h  inspect.h
│       ├── platform_win32.h  platform_macos.h  platform_android.h      # 平台扩展
│       ├── gpu_d3d11.h  gpu_vulkan.h  gpu_metal.h                      # 外部资源导入（嵌入）
│       └── backend/                  # 后端 SPI（平台、GPU、音频后端作者使用）
├── src/
│   ├── core/
│   ├── image/
│   ├── platform/
│   │   ├── common/  sdl3/  host/  android/  win32/(按 PoC 结论)
│   ├── gpu/
│   │   ├── common/  d3d11/  vulkan/  metal/  d3d12/(待定)
│   ├── text/
│   ├── render2d/
│   │   └── shaders/{src,generated}/
│   ├── animation/
│   ├── ui/
│   │   └── widgets/                  # 基础控件，每个控件一个 .c，可被链接器剥离
│   ├── layout/
│   │   ├── syntax/                   # 仅依赖 Core
│   │   └── runtime/                  # 依赖 UI
│   ├── app/
│   ├── audio/
│   ├── media/
│   ├── game2d/
│   ├── render3d/
│   ├── scene3d/
│   └── inspect/
├── extensions/                       # Lunivect::Ext::<Name>
│   ├── hexview/  codeeditor/  terminalview/  disasmview/  graphview/  nodeeditor/
│   ├── timeline/  waveformview/  spectrumview/  videoview/  viewport3d/  lua/
├── studio/                           # Lunivect Studio（应用，使用框架自身）
├── tools/
│   ├── cli/                          # lunivect 命令行
│   ├── layoutc/  lnvl-ls/            # 布局编译器、语言服务器
│   ├── lnvl-widgets/                 # 两者共用：读 --widgets 的文件
│   ├── shaderc/
│   ├── amalgamate/
│   ├── metagen/                      # 从控件元数据生成 Schema/文档/绑定
│   ├── brand/                        # 图标导出
│   └── known_issues.py               # 已知问题条目校验、列出与总表快照渲染
├── bindings/                         # 远期：cpp/ rust/ zig/ python/（Phase 8）
├── metadata/                         # 控件/属性/事件元数据（单一真相来源，见 UI 文档 §8）
├── schemas/                          # 由 metadata 生成的 JSON Schema（生成物入库并由 CI 校验）
├── specs/                            # 规范性文本：layout.ebnf、lnvlb 二进制格式、协议
├── assets/
│   └── branding/
├── examples/
│   ├── hello/  embed-d3d11/  embed-vulkan/  render2d-only/  layout-basics/  …
├── apps/                             # 官方验证项目
│   ├── gallery/  rhythm/  binary-viewer/  model-viewer/   # Opus 播放器在其独立仓库中迁移
├── tests/
│   ├── unit/  conformance/  golden/  embed/  configs/  amalgamation/  fuzz/  ui/  soak/
├── benchmarks/
├── poc/                              # Phase 0/1 实验代码，**不是正式实现**（见 §3）
├── third_party/
│   ├── MANIFEST.json  patches/  <name>/
├── docs/
│   ├── README.md                     # 文档索引
│   ├── architecture/  rendering/  text/  ui/  layout/  studio/  multimedia/
│   ├── api/  performance/  security/  ai/  validation/  poc/  tasks/  status/
│   ├── known-issues/                 # 已知问题唯一事实来源（每条 KI-<NNN>.md；Neon 120–299 / Claude 300–399 / 其他 400+）
│   ├── handoff/                      # 各任务独立交接文档
│   ├── adr/  rfc/
├── cmake/
├── CMakeLists.txt  CMakePresets.json
├── README.md  BRAND.md  ARCHITECTURE.md  ROADMAP.md
├── AGENTS.md  CONTRIBUTING.md  SECURITY.md
├── PROJECT_STATUS.md  DECISIONS.md  TASKS.md  TECH_DEBT.md  KNOWN_ISSUES.md  HANDOFF.md  # KNOWN_ISSUES.md 为 tools/known_issues.py render 生成的快照
├── SKILL.md  llms.txt  llms-full.txt  # Phase 2 起由 metadata 生成（见 AI 文档）
└── LICENSE                           # 待 ADR-0009 确认后添加
```

## 2. 相对参考结构的调整及理由

| 调整 | 理由 |
|---|---|
| `src/graphics` → `src/gpu` + `src/render2d` + `src/render3d` | 三者依赖关系不同；Embedded 只需 gpu + render2d |
| 新增 `src/image`、`src/app`、`src/inspect` | 见模块文档开头 |
| 后端放在各模块子目录（`src/gpu/d3d11/`） | 后端与接口共同演进；合并发行版按目录抽取后端文件 |
| `layout/` 拆 `syntax/` 与 `runtime/` | 编译器/LSP/Studio 不应依赖 UI 与 GPU |
| 新增 `metadata/` | 控件元数据是单一真相来源；`schemas/` 是其生成物 |
| 新增 `apps/` | 官方验证项目与 `examples/`（教学用小样例）区分 |
| 新增 `poc/` | 实验代码物理隔离（见 §3） |
| 新增 `docs/text`、`docs/ui`、`docs/ai`、`docs/validation`、`docs/poc`、`docs/tasks`、`docs/status` | 对应 Phase 0 交付物 |
| `SKILL.md`/`llms*.txt` 延后 | 现在没有 API，提前写会成为描述不存在功能的文档（违反 §06-19） |
| `LICENSE` 延后 | 许可证在依赖审计后由 ADR-0009 确认 |

## 3. 实验代码与正式代码的区分

- 所有 PoC 位于 `poc/<poc-id>-<name>/`，每个目录必须有 `README.md` 写明：验证的问题、结论、测量数据文件、**"本目录代码不得被 src/ 引用或复制"**。
- `src/` 中不得 include `poc/` 的任何文件（CI 检查）。
- PoC 结论进入 `docs/poc/results/` 与对应 ADR；代码本身不迁移，正式实现按任务书重写并带测试。

## 4. 文件与命名约定

- C 源文件：`snake_case.c`；一个公共类型/控件一个文件为宜。
- 头文件保护：`#ifndef LUNIVECT_<MODULE>_H` 风格（不依赖 `#pragma once`，以便合并发行版拼接）。
- 行尾：仓库内统一 **LF**（`.gitattributes` 强制），Windows 专用 `.bat`/`.cmd` 例外为 CRLF。
- 编码：UTF-8 无 BOM。
