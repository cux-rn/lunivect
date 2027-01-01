# Lunivect 文档索引

> Phase 0 交付物（任务书 §32 共 30 项 + 补充要求"源码级集成与嵌入式运行"）与文件的对应关系。

| # | 交付物 | 文件 |
|---|---|---|
| 1 | 品牌设计规范 | [assets/branding/BRAND.md](../assets/branding/BRAND.md) |
| 2 | Logo 及矢量资产设计方案 | [assets/branding/](../assets/branding/)（13 个 SVG）· BRAND.md §2–3、§6 · [ADR-0010](adr/0010-brand-assets.md) |
| 3 | 产品定位与明确的非目标 | [architecture/01-product-positioning.md](architecture/01-product-positioning.md) |
| 4 | 现有框架调研与功能矩阵 | [architecture/02-landscape-survey.md](architecture/02-landscape-survey.md) |
| 5 | 至少三种可行架构路线 | [architecture/03-architecture-options.md](architecture/03-architecture-options.md)（5 条路线） |
| 6 | 技术路线权衡及推荐理由 | 同上 §3–5 · [ADR-0003](adr/0003-own-rhi-backends.md) · [ADR-0004](adr/0004-platform-sdl3-then-native.md) |
| 7 | 模块依赖拓扑图 | [architecture/04-modules.md](architecture/04-modules.md) |
| 8 | 平台抽象设计 | [architecture/10-platform.md](architecture/10-platform.md) |
| 9 | GPU 后端与 RHI 设计 | [rendering/01-rhi.md](rendering/01-rhi.md) |
| 10 | Renderer2D / Renderer3D 架构 | [rendering/02-renderer2d.md](rendering/02-renderer2d.md) · [rendering/03-renderer3d-scene3d.md](rendering/03-renderer3d-scene3d.md) |
| 11 | UI 对象模型 | [ui/01-ui-object-model.md](ui/01-ui-object-model.md) |
| 12 | 内存与资源生命周期规范 | [architecture/07-memory-and-lifetime.md](architecture/07-memory-and-lifetime.md) |
| 13 | 线程模型 | [architecture/08-threading.md](architecture/08-threading.md) |
| 14 | 帧调度系统 | [architecture/09-frame-scheduling.md](architecture/09-frame-scheduling.md) |
| 15 | 多媒体时钟模型 | [multimedia/01-time-and-clocks.md](multimedia/01-time-and-clocks.md) |
| 16 | Layout 正式语法草案 | [layout/01-layout-language.md](layout/01-layout-language.md) · [../specs/layout.ebnf](../specs/layout.ebnf) · [layout/02-compiler-pipeline.md](layout/02-compiler-pipeline.md) |
| 17 | Studio 文档模型 | [studio/01-document-model.md](studio/01-document-model.md) |
| 18 | Studio 界面与交互设计 | [studio/02-ui-interaction-design.md](studio/02-ui-interaction-design.md) |
| 19 | C API 示例 | [api/01-c-api-conventions.md](api/01-c-api-conventions.md)（Standalone、只用 Render2D 嵌入、嵌入完整 UI、源码集成） |
| 20 | 第三方依赖及许可证矩阵 | [architecture/14-dependencies.md](architecture/14-dependencies.md) |
| 21 | 性能预算 | [performance/01-budget.md](performance/01-budget.md) |
| 22 | 性能基准测试规范 | [performance/02-benchmark-spec.md](performance/02-benchmark-spec.md) |
| 22a | 向量指令 | [performance/03-vector-instructions.md](performance/03-vector-instructions.md) |
| 22b | 长稳测试 | [performance/04-soak.md](performance/04-soak.md) |
| 23 | 安全威胁模型 | [security/01-threat-model.md](security/01-threat-model.md) · [../SECURITY.md](../SECURITY.md) |
| 24 | 跨平台策略 | [architecture/11-cross-platform.md](architecture/11-cross-platform.md) |
| 25 | 构建、测试与发布方案 | [architecture/12-build-test-release.md](architecture/12-build-test-release.md) |
| 26 | 工程目录结构 | [architecture/13-repo-layout.md](architecture/13-repo-layout.md) |
| 27 | 分阶段路线图 | [../ROADMAP.md](../ROADMAP.md) |
| 28 | 关键技术风险 | [architecture/15-risks.md](architecture/15-risks.md) |
| 29 | PoC 验证计划 | [poc/01-poc-plan.md](poc/01-poc-plan.md) |
| 30 | 交给 Neon 的首阶段任务书 | [tasks/phase1-taskbook.md](tasks/phase1-taskbook.md) · [../TASKS.md](../TASKS.md) |
| 补充 | 源码级集成与嵌入式运行（Context、双形态、宿主资源、合并发行版、Android） | [architecture/05-context-and-embedding.md](architecture/05-context-and-embedding.md) · [ADR-0007](adr/0007-context-no-globals.md) |

## 其他设计文档

| 主题 | 文件 |
|---|---|
| 需求审查（矛盾、风险、修正建议） | [architecture/00-requirements-review.md](architecture/00-requirements-review.md) |
| Core 基础设施 | [architecture/06-core.md](architecture/06-core.md) |
| 文本系统 | [text/01-text-system.md](text/01-text-system.md) |
| 音频 | [multimedia/02-audio.md](multimedia/02-audio.md) |
| 媒体 | [multimedia/03-media.md](multimedia/03-media.md) |
| Game2D 与音游时间设计 | [multimedia/04-game2d-and-rhythm.md](multimedia/04-game2d-and-rhythm.md) |
| AI Native 开发体系 | [ai/01-ai-native.md](ai/01-ai-native.md) |
| 官方验证项目与验收指标 | [validation/01-reference-apps.md](validation/01-reference-apps.md) |
| 请人听一遍读屏：旁白和 TalkBack 各五分钟 | [validation/04-screen-readers.md](validation/04-screen-readers.md) |
| 功能状态矩阵 | [status/feature-matrix.md](status/feature-matrix.md) |
| **1.0 开发者教程** | [guides/README.md](guides/README.md)（入门/SDK/合并版、Render2D+Text、UI、Layout、Audio、嵌入引擎） |
| **0.x → 1.0 迁移指南** | [migration/0.x-to-1.0.md](migration/0.x-to-1.0.md) |
| **1.0 稳定范围与 ABI 基线** | [../specs/1.0-stable-scope.md](../specs/1.0-stable-scope.md) · [../specs/abi-1.0.json](../specs/abi-1.0.json) |
| API 参考（由头文件生成，14 份） | [api/reference/](api/reference/README.md) · [api/widgets/](api/widgets/README.md) |
| 各阶段任务书（Phase 1–4S） | [tasks/phase1-taskbook.md](tasks/phase1-taskbook.md) · [tasks/phase2-taskbook.md](tasks/phase2-taskbook.md) · [tasks/phase3-taskbook.md](tasks/phase3-taskbook.md) · [tasks/phase4-taskbook.md](tasks/phase4-taskbook.md) · [tasks/phase4s-taskbook.md](tasks/phase4s-taskbook.md) |
| PoC 结论（Phase 0B–4） | [poc/results/phase0b-answered-by-phase1.md](poc/results/phase0b-answered-by-phase1.md) |
| 基准与 Fuzz 报告 | [../reports/](../reports/)（`tools/bench/bench.py`、`tools/fuzz/run_campaign.py` 生成） |
| ADR / RFC / 决定记录 | [adr/](adr/) · [rfc/](rfc/) · [decisions/](decisions/README.md)（2026-12-23 起新决定；历史见 [../DECISIONS.md](../DECISIONS.md)） |

## 阅读顺序建议

新加入者：`../ARCHITECTURE.md` → `architecture/00-requirements-review.md` → `architecture/04-modules.md` → `architecture/05-context-and-embedding.md` → 与自己任务相关的模块文档。
