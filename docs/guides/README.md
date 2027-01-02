# Lunivect 1.0 开发者教程

> 面向使用 Lunivect C17 / C++17 公共 API 构建独立或嵌入式原生应用的开发者。
> 全部 1.0 稳定公共接口以 `include/lunivect/` 头文件与 [API 参考](../api/reference/README.md) 为准。

## 教程目录

| # | 教程 | 涵盖内容 | 对应可编译示例 |
|---|---|---|---|
| 1 | [快速开始：构建、SDK 与合并发行版](01-getting-started.md) | 源码预设、`find_package(Lunivect)`（静态/动态）、`amalgamate` 单文件接入、最小应用骨架、读写 JSON | [`examples/hello-quad/`](../../examples/hello-quad/) · [`examples/hello-ui/`](../../examples/hello-ui/) |
| 2 | [Render2D 与 Text 绘制](02-render2d-and-text.md) | 2D 图元/渐变/阴影/矢量路径/图层裁剪/自定义着色器、文本排版、多脚本系统字体与彩色 Emoji | [`examples/hello-ui/`](../../examples/hello-ui/) · [`apps/gallery/`](../../apps/gallery/) |
| 3 | [UI 控件、主题与无障碍](03-ui-and-themes.md) | 保留模式节点树、8 层属性与动画、内置主题/密度、分组登记的内置控件、命令与弹出层、`ListView` 虚拟化、广色域和 HDR、SVG 图标和插图 | [`examples/hello-ui/`](../../examples/hello-ui/) · [`apps/gallery/`](../../apps/gallery/) |
| 4 | [Layout 声明式布局与工具链](04-layout-workflow.md) | `.lnvl` 语法（Lua 5.4 子集）、附加属性、`Component`/`Theme`/`Repeat`/`when`、`LnvStore` 绑定、`layoutc` 与 `lnvl-ls` | [`examples/layout-demo/`](../../examples/layout-demo/) |
| 5 | [Audio 音频播放与时钟同步](05-audio-and-clocks.md) | `STANDARD`/`LOW_LATENCY`/`BITPERFECT`/`CREATIVE` 模式、音频线程铁律、总线/EQ/限幅/频谱抽头、`LnvClockMap` 与 `@stability experimental` 边界 | [`apps/player-demo/`](../../apps/player-demo/) |
| 6 | [嵌入既有 D3D11 / Vulkan / Metal 引擎](06-embedding.md) | 导入宿主 GPU 设备与纹理、`LnvUiHostServices`、帧内录制与设备丢失恢复、稳态零分配约定 | [`examples/embed-d3d11/`](../../examples/embed-d3d11/) · [`examples/embed-vulkan/`](../../examples/embed-vulkan/) · [`examples/embed-ui/`](../../examples/embed-ui/) |
| 7 | [怎么自己做控件](07-custom-widgets.md) | 从 60 行的最小控件到十六进制查看器、终端这类专业控件：属性、写字、主题令牌、输入、任意大的内容、读屏、`.lnvl`、测试 | [`examples/custom-widget/`](../../examples/custom-widget/) · [`examples/widget-test-host/`](../../examples/widget-test-host/) |
| 8 | [iOS 和 iPadOS](08-ios.md) | 入口 `lnv_ios_main`、前后台、安全区、`Info.plist`、编译和打包、没有 Mac 时怎么办 | [`examples/device-test/`](../../examples/device-test/) |
| 9 | [从零开始做一个 iOS 程序](09-ios-app.md) | 空的 Xcode 工程到装上手机：安装包、C 和 Swift 各一份、签名、分成几个部分、体积、后台播放、隐私清单、发布自己的包 | [`examples/ios-app/`](../../examples/ios-app/) |
| 10 | [从零开始做一个安卓程序](10-android-app.md) | 空文件夹到装上手机：AAR、工程的每个文件、打开文件、锁屏播放、权限（一小段 Java）、体积、发布、出错时 | [`examples/android-app/`](../../examples/android-app/) |
| 11 | [已知的限制](11-known-limits.md) | 1.0 里知道但没有改的事：什么时候会碰到、怎么办；MSVC `/O2` 编错循环 | |
| 12 | [Windows 分发：Microsoft Store 与 winget](12-distribute-windows.md) | Partner Center 账户、MSIX 与签名 MSI/EXE、WACK、隐私政策与能力声明、winget 多文件 YAML 清单与 10 步校验 | — |
| 13 | [macOS 分发：Mac App Store 与公证](13-distribute-macos.md) | Apple 开发者账户、Developer ID + Hardened Runtime + `notarytool`/`stapler`、Mac App Store 沙盒与隔离属性、IME 与音频 | — |
| 14 | [Linux 分发：Flathub 与 AppImage](14-distribute-linux.md) | Flathub 提交流程、MetaInfo 与 `flatpak-builder-lint`、最小权限与 XDG Portal/MPRIS、AppImage AppDir 与 FUSE 2 | — |
| 15 | [Android 分发：Google Play](15-distribute-android.md) | Play Console 账户与 12 人 14 天封闭测试、AAB 与 Play App Signing、API 36 与 16 KB 页对齐、Data safety 与前台媒体服务声明 | [`examples/android-app/`](../../examples/android-app/) |
| 16 | [iOS / iPadOS 分发：App Store](16-distribute-ios.md) | Apple 开发者账户与 TestFlight、Xcode/SDK 时限、`PrivacyInfo.xcprivacy` 与 `privacy.py`、后台音频、`Info.plist` 与常见拒审 | [`examples/ios-app/`](../../examples/ios-app/) |

## 延伸阅读

- **从 0.x 升级**：[0.x 到 1.0 迁移指南](../migration/0.x-to-1.0.md)
- **稳定范围与 ABI 契约**：[`specs/1.0-stable-scope.md`](../../specs/1.0-stable-scope.md) · [RFC-0021](../rfc/0021-host-interface-evolution-and-abi.md)
- **AI 编码助手上下文**：[`SKILL.md`](../../SKILL.md) · [`llms.txt`](../../llms.txt) · [`llms-full.txt`](../../llms-full.txt)
- **模块状态与已知限制**：[功能状态矩阵](../status/feature-matrix.md) · [`KNOWN_ISSUES.md`](../../KNOWN_ISSUES.md)
