<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/branding/lockup-horizontal.svg">
    <img alt="Lunivect" src="assets/branding/lockup-horizontal-light.svg" height="72">
  </picture>
</p>

<p align="center"><b>Build native. Create freely.</b><br>
Cross-platform Native Graphics &amp; Multimedia Framework</p>

---

> **Status: Phase 0 — design only. There is no framework code yet.**
> Everything below describes the planned architecture. Nothing here is a measured result or a working feature.

## What Lunivect is

A modular native graphics and multimedia framework written in C17 with a C ABI:

- **Standalone** — build complete desktop applications (windows, retained-mode UI, declarative layouts, a visual designer).
- **Embedded** — drop the renderer or the UI into an existing program, Dear ImGui style, without taking over its window, message loop, threads or GPU device.
- **Multimedia first** — audio, media and display clocks are mapped explicitly, so UI animation, games and A/V stay in sync.
- **AI-native, correctness first** — one metadata source generates docs, schemas, designer panels and validation, so AI assistants can build real native apps instead of web pages in a window.

## 中文简介

Lunivect 是跨平台原生图形与多媒体开发框架：C17 实现、C ABI 接口、模块化可裁剪；既能像 Qt 一样开发独立应用，也能像 Dear ImGui 一样嵌入现有程序。当前处于 **Phase 0（设计阶段）**，仓库中只有设计文档与品牌资产，没有框架代码。

## Where to start

| You want to… | Read |
|---|---|
| Understand the architecture | [ARCHITECTURE.md](ARCHITECTURE.md) |
| See all Phase 0 deliverables | [docs/README.md](docs/README.md) |
| Know what is decided and what is open | [DECISIONS.md](DECISIONS.md) · [docs/architecture/00-requirements-review.md](docs/architecture/00-requirements-review.md) |
| See the plan | [ROADMAP.md](ROADMAP.md) · [TASKS.md](TASKS.md) |
| Contribute (humans or AI agents) | [AGENTS.md](AGENTS.md) · [CONTRIBUTING.md](CONTRIBUTING.md) |
| Use the brand | [assets/branding/BRAND.md](assets/branding/BRAND.md) |

## License

[MIT](LICENSE) ([ADR-0009](docs/adr/0009-project-license.md)). The license covers code and assets, not the trademark. The name "Lunivect" has not yet been checked for trademark or registry availability.
