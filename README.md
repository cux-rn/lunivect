<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/branding/lockup-horizontal.svg">
    <img alt="Lunivect" src="assets/branding/lockup-horizontal-light.svg" height="72">
  </picture>
</p>

<p align="center"><b>Build native. Create freely.</b><br>
Cross-platform Native Graphics &amp; Multimedia Framework</p>

---

> **Status: early foundation.** Phase 0 design is complete. The Core module (memory, containers,
> UTF-8, threads, jobs, clocks, logging, diagnostics, files, context) exists and is tested in CI.
> The GPU module has its backend-independent common layer (validation, frames, deferred destruction,
> upload memory) but no real backend yet, so nothing renders. Windows, UI and text do not exist yet.
> See [docs/status/feature-matrix.md](docs/status/feature-matrix.md).

## What Lunivect is

A modular native graphics and multimedia framework written in C17 with a C ABI:

- **Standalone** — build complete desktop applications (windows, retained-mode UI, declarative layouts, a visual designer).
- **Embedded** — drop the renderer or the UI into an existing program, Dear ImGui style, without taking over its window, message loop, threads or GPU device.
- **Multimedia first** — audio, media and display clocks are mapped explicitly, so UI animation, games and A/V stay in sync.
- **AI-native, correctness first** — one metadata source generates docs, schemas, designer panels and validation, so AI assistants can build real native apps instead of web pages in a window.

## 中文简介

Lunivect 是跨平台原生图形与多媒体开发框架：C17 实现、C ABI 接口、模块化可裁剪；既能像 Qt 一样开发独立应用，也能像 Dear ImGui 一样嵌入现有程序。当前处于 **Phase 1 早期**：设计文档已完成，Core 模块已实现并有测试；GPU 模块有了与后端无关的公共层，但还没有真实的 D3D11/Vulkan 后端，所以还不能渲染；窗口、UI、文字尚未开始。

## Where to start

| You want to… | Read |
|---|---|
| Understand the architecture | [ARCHITECTURE.md](ARCHITECTURE.md) |
| See all Phase 0 deliverables | [docs/README.md](docs/README.md) |
| Know what is decided and what is open | [DECISIONS.md](DECISIONS.md) · [docs/architecture/00-requirements-review.md](docs/architecture/00-requirements-review.md) |
| See the plan | [ROADMAP.md](ROADMAP.md) · [TASKS.md](TASKS.md) |
| Contribute (humans or AI agents) | [AGENTS.md](AGENTS.md) · [CONTRIBUTING.md](CONTRIBUTING.md) |
| Use the brand | [assets/branding/BRAND.md](assets/branding/BRAND.md) |

## Building

Requirements: CMake ≥ 3.25, Ninja, and MSVC 2022 / clang / gcc.

```sh
# Windows (from a "x64 Native Tools" developer prompt)
cmake --preset win-msvc-debug && cmake --build --preset win-msvc-debug && ctest --preset win-msvc-debug
# Linux
cmake --preset linux-clang-asan && cmake --build --preset linux-clang-asan && ctest --preset linux-clang-asan
```

Using Core from your own CMake project after `cmake --install`:

```cmake
find_package(Lunivect 0.1 REQUIRED)
target_link_libraries(my_app PRIVATE Lunivect::Core)
```

## License

[MIT](LICENSE) ([ADR-0009](docs/adr/0009-project-license.md)). The license covers code and assets, not the trademark. The name "Lunivect" has not yet been checked for trademark or registry availability.
