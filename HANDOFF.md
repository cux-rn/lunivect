# HANDOFF — 交接记录

> 每次工作结束时更新。只写真实状态，不依赖任何人的聊天记忆。最新的记录放在最上面。

---

## 2026-12-01 · Claude（首席架构师）· Phase 0 设计初稿

### 做了什么
- 品牌：`assets/branding/` 下 13 个 SVG（主标志按原稿、小尺寸版、深/浅/单色版、字标与浅色字标、横/纵组合及浅色版、Studio 图标、favicon）与 `BRAND.md`。
- 架构与规范：`docs/` 下全部 Phase 0 交付物，索引见 `docs/README.md`；根目录治理文件；ADR 0001–0010；`specs/layout.ebnf`。
- Neon 任务书：`docs/tasks/phase1-taskbook.md`；看板 `TASKS.md`。

### 怎么验证的
- 品牌 SVG：用无头 Edge 光栅化，在 Obsidian / Light Surface / 白色背景上于 16、24、32、48、64、128 px 目视检查；小尺寸版在 16/24/32 px 放大逐像素检查。对比度由脚本按 WCAG 2.x 相对亮度公式计算（结果在 BRAND.md §4.3）。
- 第三方版本与许可证：2026-12-01 通过 GitHub Releases/License API、官方下载页与许可证原文核验（来源列在依赖矩阵 §5）。
- SDL_GPU 不支持导入外部设备、无 D3D11 后端：读取 SDL3 官方 wiki 的 `SDL_CreateGPUDeviceWithProperties` 属性列表核实。
- **没有运行任何框架代码**——仓库里没有框架代码。

### 未完成 / 未验证
- 全部 PoC 未执行；所有性能数字是目标而非实测。
- 名称/商标/包名/扩展名冲突未核验（刻意未把未公开的项目名提交给外部搜索服务）。
- 依赖矩阵中 5 项未核验（KNOWN_ISSUES KI-002）。
- 工作目录不是 git 仓库；未建立 CI。
- 没有非作者复核。

### 待负责人决定
见 `DECISIONS.md` "待负责人决定"表。

### 下一位接手者
- **Neon**：从 `docs/tasks/phase1-taskbook.md` 的 Phase 0b（T0-POC-1）开始。T0-POC-3、5、T1、L 可在 T0-POC-1 之后并行。
- **GPT/Codex**：建议先做 T0-REVIEW：复核 `docs/architecture/00-requirements-review.md`、`03-architecture-options.md`、`05-context-and-embedding.md`、`docs/rendering/01-rhi.md`，意见写入 `DECISIONS.md`。

### 待架构决定（开发者提出）
（空）
