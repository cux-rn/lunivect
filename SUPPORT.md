# 支持与版本维护政策（Support Policy）

> 状态：**1.0 草案**（维护窗口与最低系统/工具链淘汰通知期已按 `TR-DOC-01` 拟定，正式 `v1.0.0` 发布前由维护者最终确认；安全策略见 [SECURITY.md](SECURITY.md)）。

## 1. 获取帮助与报告问题

遇到编译、运行或接口问题时，请按以下顺序排查与反馈：

1. **先查排障与已知限制**：
   - 常见问题与诊断方法：[docs/guides/18-troubleshooting.md](docs/guides/18-troubleshooting.md)
   - 1.0 已知限制列表：[docs/guides/11-known-limits.md](docs/guides/11-known-limits.md)
   - 模块与平台实测状态：[docs/status/feature-matrix.md](docs/status/feature-matrix.md)
2. **提交 Bug 报告或使用问题**：
   - 在 GitHub Issues 提交：<https://github.com/cux-rn/lunivect/issues>
   - 请尽量提供：
     - Lunivect 版本或提交哈希（`lnv_version()` / `git rev-parse HEAD`）与构建方式（CMake 预设、SDK 包、单文件合并版、AAR 或 XCFramework）；
     - 操作系统版本、CPU 架构、Linux 显示服务器（X11 / Wayland）及 DPI 缩放比；
     - GPU 型号、驱动版本与实际选用的后端（`LnvGpuCaps.backend`、`LnvGpuCaps.device_name`、`LnvGpuCaps.software`）；
     - 最小可复现 C/C++ 或 `.lnvl` 代码片段，以及 `lnv_context_last_error(ctx)` / `Lunivect` 日志输出；
     - 若为特定真机或显示问题，建议附上 `examples/device-test` 的检查报告。
3. **报告安全漏洞**：
   - **请勿公开提 Issue 或 Pull Request**。请按照 [SECURITY.md](SECURITY.md) 通过 GitHub 私密漏洞报告渠道提交：<https://github.com/cux-rn/lunivect/security/advisories/new>。

## 2. 版本维护周期与兼容性承诺（`1.x`）

本项目的 1.0 稳定范围与 ABI 演化规则以 [ADR-0024](docs/adr/0024-what-1.0-promises.md)、[RFC-0021](docs/rfc/0021-host-interface-evolution-and-abi.md) 与 [`specs/1.0-stable-scope.md`](specs/1.0-stable-scope.md) 为准：

- **1.0 发布前（当前预发布阶段）**：仅维护 `main` 分支的最新代码，不做历史提交回移（与 [SECURITY.md](SECURITY.md) 一致）。
- **1.0 发布后的接口分级**：
  - **`@stability stable`**：整个 `1.x` 系列保持源码与二进制向后兼容；描述符与宿主回调表仅允许在尾部新增字段并通过 `size` 字段区分版本，由 `tools/checks/check_abi.py` 在 CI 强制守卫。
  - **`@stability experimental`**：随 1.0 一同发布、测试与编写文档（如 `Lunivect::Media`、`Render3D` / `Scene3D`、`Game2D`、`LnvAudioDsp` 变速变调与波形构建器、`Lunivect::Inspect`、`ParticleView`、`ui_machine.h`、`ext/svg.h`、`ext/model_import.h`、`ext/viewport3d.h`），但可能在 `1.x` 次版本中演进或调整，变动会记录在发布说明与迁移指南中。
- **维护窗口与安全补丁回移（1.0 拟定策略，待维护者签字确认）**：
  - **最新 `1.x` 次版本分支**：接收常规缺陷修复、平台适配更新与安全补丁。
  - **上一个 `1.(x-1)` 次版本分支**：在 `1.x` 发布后维持 **6 个月** 的高危安全漏洞与严重崩溃回移窗口。
  - 本项目由个人维护，响应与回移时限为尽最大努力的目标而非 SLA 保证（安全响应目标见 [SECURITY.md](SECURITY.md)）。

## 3. 支持的平台与测试分级

与 [ADR-0024 §6](docs/adr/0024-what-1.0-promises.md) 及 [docs/status/feature-matrix.md](docs/status/feature-matrix.md) 保持一致：

| 平台 | 最低系统要求 | 图形后端 | 当前验证范围 |
|---|---|---|---|
| **Windows x64** | Windows 10 1809+（MSVC 2022 / clang-cl） | D3D11、D3D12、Vulkan、GLES3 | 正式支持（CI + 本机实测；Win10 22H2 见 `feature-matrix.md`） |
| **Linux x64** | 主流发行版（GCC / Clang，X11 / Wayland） | Vulkan、GLES3 / GL 3.3 | 正式支持（CI 覆盖 Xvfb / weston / Lavapipe / llvmpipe） |
| **macOS arm64** | macOS 12.0+（Xcode 16+ / AppleClang） | Metal | 正式支持（CI 虚拟机全量覆盖；真机实测状态见 `feature-matrix.md`） |
| **Android arm64 / x86_64** | Android 8.0（API 26+，NDK r30） | Vulkan、OpenGL ES 3.0 | 正式支持（NDK 交叉编译 CI + Adreno 真机实测；Mali / PowerVR 未测） |
| **iOS / iPadOS arm64** | iOS 15.0+（A11 及更新，Xcode 16+） | Metal | 正式支持（arm64 模拟器 CI + iPad Pro M4 实测；iPhone 真机未测） |
| **Windows ARM64** | Windows 11 ARM64（MSVC / clang-cl） | D3D11、D3D12 | 实验性 / 尽力支持（GitHub ARM64 虚拟机 CI 覆盖，真机未测） |

各系统可选能力（如透明叠加窗、全局热键、窗口材质、回收站、无障碍读屏）请始终在运行时查询能力位（`LnvPlatformCapsEx`、`LnvGpuCaps`），不要按平台名称硬编码假设。

## 4. 最低系统与工具链淘汰通知期（1.0 拟定策略，待维护者签字确认）

- 在 `1.x` 生命周期内，如需提高最低操作系统版本、提高编译器/CMake 最低要求或弃用某个图形/平台后端：
  - 将至少提前 **1 个次版本** 且不少于 **6 个月** 在 `CHANGELOG.md`、发布说明与本文件中预告，并在迁移指南给出替代方案。
  - 若因上游应用商店或系统 SDK 的强制截止日期（例如 Apple Xcode / iOS SDK 上传门槛或 Google Play `targetSdk` / 16 KB 页要求）必须提前跟进构建工具链，将随该次更新的发布说明与对应分发指南同步说明。

## 5. 相关文档

- 快速开始与构建：[docs/guides/01-getting-started.md](docs/guides/01-getting-started.md)
- 排障手册：[docs/guides/18-troubleshooting.md](docs/guides/18-troubleshooting.md)
- 已知限制：[docs/guides/11-known-limits.md](docs/guides/11-known-limits.md)
- 0.x 到 1.0 迁移指南：[docs/migration/0.x-to-1.0.md](docs/migration/0.x-to-1.0.md)
- 安全策略：[SECURITY.md](SECURITY.md)
- 参与贡献：[CONTRIBUTING.md](CONTRIBUTING.md)
- 许可与商标：[LICENSE](LICENSE) · [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) · [TRADEMARK.md](TRADEMARK.md)
