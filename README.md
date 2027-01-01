<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/branding/lockup-horizontal.svg">
    <img alt="Lunivect" src="assets/branding/lockup-horizontal-light.svg" height="72">
  </picture>
</p>

<p align="center"><b>Build native. Create freely.</b><br>
Cross-platform Native Graphics &amp; Multimedia Framework</p>

---

> **Status: Phase 5 &amp; Phase 7 (`in progress`), Phase 6 core (`done (CI)`) toward 1.0.**
> Phase 1–4S, Phase 6 core (`D3D12`, GPU 3D/compute extensions, `Render3D`, `Scene3D`, `Ext::ModelImport`) and
> desktop platform integration (`T5-PLAT-01`) are implemented and tested in CI across Windows x64 (D3D11/D3D12/Vulkan),
> Linux x64 (Vulkan, X11/Wayland), macOS arm64 (Metal, Core Text), and Android arm64 cross-builds.
> The OpenGL ES 3.0 / GL 3.3 backend and the Android (`GameActivity`) platform layer are `in progress`.
> See [docs/status/feature-matrix.md](docs/status/feature-matrix.md), [ROADMAP.md](ROADMAP.md), and [TASKS.md](TASKS.md).

## What Lunivect is

A modular native graphics, UI, 3D, and multimedia framework written in C17 (and clean C++17) with a versioned C ABI:

- **Standalone** — build native desktop applications and tool/IDE workspaces (retained-mode UI, themes, declarative `.lnvl` layouts, LSP tooling).
- **Embedded** — drop `Render2D` or the full `UI` into an existing D3D11, D3D12, Vulkan, or Metal program without taking over its window, message loop, threads, or GPU device.
- **Multimedia first** — audio, media, and display clocks are mapped explicitly (`LnvClockMap`), so UI animation, rhythm games, and A/V playback stay in sync.
- **AI-native, correctness first** — one metadata source generates headers, schemas, widget docs, `SKILL.md`, `llms.txt`, and compiler checks so AI assistants build native apps instead of web pages in a window.

## Implemented vs. In Progress / Not Started

Counts and statuses below are derived from [metadata/widgets/](metadata/widgets/), [docs/api/reference/README.md](docs/api/reference/README.md), and [docs/status/feature-matrix.md](docs/status/feature-matrix.md):

### Implemented (`done (CI)`)

- **Core, Image, Platform & App** — allocators, generational handles, job executor, clocks, sandboxed FS, document undo stack (`LnvUndoStack`, experimental), PNG/JPEG/GIF/APNG/WebP decode (still and moving), SDL3 & Host platform backends, multi-window metadata/mixed-DPI coordinates, cross-window IME coordination, multi-format MIME & BMP image clipboard, outgoing OS drag-and-drop (Win32 OLE, macOS, X11 XDND, Wayland), optional system tray, OS high-contrast/reduced-motion/accent preferences, preferred locales & RTL text direction, macOS native global `NSMenu` app menu, frame loop & device-loss recovery.
- **GPU & 3D (`Phase 6` core)** — **D3D11**, **D3D12** (SM 6.0 DXIL, D3D12MA, `gpu_d3d12.h` embedding), **Vulkan**, and **Metal** backends with depth/stencil, MSAA resolve, cubemaps, `2D_ARRAY` render targets, compute & indirect draw; **Render3D** (PBR, IBL, CSM shadows, GPU skinning & morph targets, Bloom/FXAA post-processing, 3D particles, custom 3D shaders), **Scene3D** (hierarchy & clip blending), and **Ext::ModelImport** (glTF 2.0 via `cgltf` + OBJ/MTL with fuzzers).
- **Render2D, Text & Animation** — batched 2D primitives, gradients, shadows, vector paths, custom 2D shaders; multi-script shaping/layout (HarfBuzz, FreeType, SheenBidi, libunibreak, DirectWrite / Core Text / fontconfig, COLRv1 color emoji); easings, springs, and Storyboard timelines.
- **UI & Layout — 55 concrete built-in widgets (58 metadata classes incl. abstract `Node`, `Control` and `ScrollArea`)**:
  - *Layout (10)*: `Absolute`, `Column`, `Dock`, `GlassView`, `Grid`, `Row`, `ScrollView`, `SplitView`, `Stack`, `TiltView`
  - *Basic & Input (15)*: `Button`, `Calendar`, `CheckBox`, `ColorPicker`, `ColorWell`, `ComboBox`, `DateTimePicker`, `FontPicker`, `MenuItem`, `RadioButton`, `Slider`, `SpinBox`, `Switch`, `TextArea`, `TextField`
  - *Display (16)*: `AnimatedImage`, `Canvas`, `EffectText`, `Icon`, `Image`, `MenuSeparator`, `MirrorView`, `ParticleView`, `ProgressBar`, `RichText`, `StatusBar`, `Text`, `Toast`, `Tooltip`, `VideoView`, `Viewport3D`
  - *Containers (9)*: `Dialog`, `DockSpace` (layout tree, JSON serialization, floating windows — cross-window drag tear-off/dock-back `in progress`), `Menu`, `MenuBar`, `Panel`, `Root`, `TabView`, `ToolBar`, `Window`
  - *Virtualized Data & Commands (5)*: `CommandPalette`, `ListView` (1M-row virtualized), `TableView` (1M-row virtualized with background-thread sorting), `TreeView` (100k-node virtualized), `PropertyGrid`
  - Your own widgets with scrolling, selection, IME and accessibility ([guide 07](docs/guides/07-custom-widgets.md)), the undo stack and layered settings store.
  - Dark / Light / High-Contrast built-in themes, Windows UIA (including `ITextProvider` / `ITextRangeProvider` rich text), and declarative Layout v1 (`.lnvl` / `.lnvlb` / `layoutc` / `lnvl-ls` LSP).
- **Visual effects** — liquid glass (`GlassView`), backdrop filters, tilted cards, mirrors, particles, custom filters, text effects, enter/exit/move motion, animation state machines (`RFC-0058`), window materials (Windows), wide colors and HDR (`RFC-0055`; not yet seen on a real HDR display), SVG icons and illustrations (`RFC-0056`), `Viewport3D`.
- **Audio, Media & Game2D** — playback, `BITPERFECT` path, DSP (EQ, limiter, Signalsmith Stretch, FFT), audio/video decoding (Windows MF / macOS VideoToolbox zero-copy, `dav1d`, SRT/WebVTT subtitles), and `Game2D` (`.lnvpak`, fixed-step loop, tilemaps, particles).

### Not Yet Finished (`in progress` / `not started` before 1.0)

- **Wide-color windows on Android and Wayland, window materials on macOS and Linux** (`not started`; on Windows both are done, on macOS and iOS the wide-color windows are, not yet judged by eye on a real display).
- **`DockSpace` completion (`T5-UI-07`)**: pointer drag tear-off, cross-window dock guides/dock-back, and secondary floating-window UIA (`not started`; layout tree, JSON serialization, and floating-window restore are done).
- **Drag and drop, clipboard (`T5-REF-01`)**: dragging to and from other programs on X11, Wayland and macOS through the widget API (`in progress`; inside a window and on Windows it is done).
- **Internal render graph (`T6-REF-02`)**: fewer render target switches on phones (`in progress`: measured, the first of two cases is being written).
- **Phase 7 (Compatibility & Mobile)**: OpenGL ES 3.0 / desktop OpenGL 3.3 backend (`in progress`: Render2D, Render3D/Scene3D/UI Golden, `AUTO` fallback, and the `gpu_gles3.h` embedding API are merged; `examples/embed-gles3` and Android external video texture import remain), Android (`GameActivity`) platform layer (`in progress`: lifecycle, IME mirror, insets, orientation, haptics, and system fonts are merged), multi-touch gestures (`in progress`: written, not tried on a device), iOS (`UIKit`, `implemented (untested on iPhone hardware)`: what needs no person passes in the simulator and on an iPad Pro M4, nobody has tried it by hand), accessibility bridges beyond Windows (VoiceOver on macOS and iOS is written, nobody has listened to it; Android is `not started`), and Windows ARM64 (builds and passes the tests on GitHub's virtual machines with the software renderer; untested on a real computer, Vulkan never ran).
- **Phase R (1.0 Release)**: full 1.0 API/ABI freeze across new modules, full fuzz/security closure, and hardware/interactive acceptance (`not started`).

## 中文简介

Lunivect 是跨平台原生图形、界面、3D 与多媒体开发框架：C17 实现（兼容 C++17）、版本化 C ABI、模块化可裁剪；既能开发独立桌面工具/IDE 应用，也能嵌入既有 D3D11 / D3D12 / Vulkan / Metal 程序。当前处于 **Phase 7 开发中，Phase 5、Phase 6 的功能大部分写完**：

- **已有（`done (CI)`）**：Core、Image、Platform（含多格式 MIME 与 BMP 图片剪贴板、对外拖放、系统托盘、系统偏好与 Locale/RTL、macOS 原生全局 `NSMenu`）、App、GPU（D3D11 / **D3D12** / Vulkan / Metal，含深度/MSAA/Cube/计算/间接绘制）、Render2D、**Render3D / Scene3D / Ext::ModelImport（glTF 2.0 + OBJ）**、Text（多脚本 + COLRv1 彩色 Emoji）、Animation、Layout（`.lnvl`/`.lnvlb`/`layoutc`/`lnvl-ls`）、Audio、Media、Game2D，以及 UI **55 个实体内置控件**（`metadata/widgets/` 共 58 个类，含抽象基类 `Node`/`Control`/`ScrollArea`；包含 100 万行虚拟化与后台排序 `TableView`、10 万节点 `TreeView`、`PropertyGrid`、`DockSpace`［布局树/序列化/浮动窗落地中］、`TextArea`、`ComboBox`、`SpinBox`、`RichText`、`Toast`、工作台的 `MenuBar`/`ToolBar`/`StatusBar`/`CommandPalette`、日期颜色字体的选择，与 Windows UIA 富文本；应用也能自己写完整的控件）。
- **视觉效果（`done (CI)`）**：液态玻璃 `GlassView`、毛玻璃、倾斜的卡片、镜像、粒子、自己写的滤镜、文字效果、入场和退场动效、动画状态机（`RFC-0058`）、窗口材质（Windows、macOS）、广色域和 HDR（`RFC-0055`，没有在真的 HDR 屏上看过）、SVG 图标和插图（`RFC-0056`）、三维视图 `Viewport3D`。
- **未完成（`in progress` / `not started`）**：`DockSpace` 跨窗拖拽撕裂/拖回、X11/Wayland 上和别的程序之间的控件拖放、广色域窗口（Android/Wayland）、窗口材质（Linux）、内部 Render Graph（`in progress`）、**OpenGL ES 3.0 / 桌面 GL 3.3 后端**（`in progress`：Render2D/Render3D/嵌入 API 已合入）、**Android 移动端适配**（`in progress`）、**iOS 适配**（`implemented (untested on iPhone 真机)`：不用人的部分在模拟器和 iPad Pro M4 上通过，没有人用手试过）、读屏（iOS、macOS 的 VoiceOver 写完，没有给人听过；Android、Linux 还没有）与 Windows ARM64（在 GitHub 的虚拟机上用软件渲染编过、跑过；没有在真机上试过，Vulkan 没有跑过）。详见 [docs/status/feature-matrix.md](docs/status/feature-matrix.md)。

## Where to start

| You want to… | Read |
|---|---|
| Learn Lunivect 1.0 step by step | [docs/guides/README.md](docs/guides/README.md) |
| Browse the generated C API reference (20 modules) | [docs/api/reference/README.md](docs/api/reference/README.md) |
| Upgrade from 0.x to 1.0 | [docs/migration/0.x-to-1.0.md](docs/migration/0.x-to-1.0.md) |
| Use Lunivect with an AI coding assistant | [SKILL.md](SKILL.md) · [llms.txt](llms.txt) · [llms-full.txt](llms-full.txt) |
| Understand the architecture & 1.0 stable scope | [ARCHITECTURE.md](ARCHITECTURE.md) · [specs/1.0-stable-scope.md](specs/1.0-stable-scope.md) |
| See all design docs, ADRs, RFCs, and decisions | [docs/README.md](docs/README.md) · [docs/decisions/](docs/decisions/README.md) · [DECISIONS.md](DECISIONS.md) |
| See roadmap & task status | [ROADMAP.md](ROADMAP.md) · [TASKS.md](TASKS.md) · [KNOWN_ISSUES.md](KNOWN_ISSUES.md) |
| Contribute (humans or AI agents) | [AGENTS.md](AGENTS.md) · [CONTRIBUTING.md](CONTRIBUTING.md) |
| Use the brand & trademark | [assets/branding/BRAND.md](assets/branding/BRAND.md) · [TRADEMARK.md](TRADEMARK.md) |

## Building

Requirements: CMake ≥ 3.25, Ninja, and MSVC 2022 / clang / gcc.

```sh
# Windows (from an "x64 Native Tools" developer prompt)
cmake --preset win-msvc-release && cmake --build --preset win-msvc-release && ctest --preset win-msvc-release --output-on-failure
# Linux
cmake --preset linux-gcc-release && cmake --build --preset linux-gcc-release && ctest --preset linux-gcc-release --output-on-failure
# macOS (arm64)
cmake --preset macos-clang-debug && cmake --build --preset macos-clang-debug && ctest --preset macos-clang-debug --output-on-failure
```

Using Lunivect from your own CMake project after `cmake --install`:

```cmake
find_package(Lunivect REQUIRED)
# Single shared library covering all 1.0 stable modules (recommended if your app also uses SDL3):
target_link_libraries(my_app PRIVATE Lunivect::Lunivect)
# Or link individual static modules:
# target_link_libraries(my_app PRIVATE Lunivect::App Lunivect::Layout)
```

For no-CMake single-file integration (`core`, `render2d`, `ui`, `full` profiles), see [docs/guides/01-getting-started.md](docs/guides/01-getting-started.md).

## License & Trademark

Code and assets are licensed under [MIT](LICENSE) ([ADR-0009](docs/adr/0009-project-license.md)); third-party dependency licenses (including Unicode License v3) are collected in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt). Brand and trademark boundaries are documented in [TRADEMARK.md](TRADEMARK.md).
