# ADR-0004: 平台层采用自有接口；桌面初期用 SDL3 后端，Android 自研，按需增加原生后端

- 状态：**Proposed**（PoC-3 后转 Accepted 或修订）
- 日期：2026-12-01
- 提出：Claude

## 背景
任务书 §10 要求比较 SDL3、完全自研、SDL3 起步后按需替换三条路线，且不预设全自研更好。

## 决策
1. Lunivect 定义自己的 Platform 公共 API 与后端 SPI；上层模块不包含 SDL 头文件。
2. 后端：`sdl3`（Windows/macOS/Linux 桌面，Phase 1）、`host`（Embedded，Phase 1）、`android`（基于 GameActivity，Phase 2 PoC）、`win32`（仅当 PoC-3 发现 SDL3 在输入法/自定义标题栏/输入时间戳/体积上不达标时）。
3. SDL3 不承担的能力（通知、强调色、无障碍）由 Lunivect 原生实现。

## 备选方案
| 方案 | 为何未选 |
|---|---|
| 完全自研 | 在产生用户价值前需写 6 套平台层，风险集中在 Linux 细节 |
| SDL3 包括 Android | SDL Android 路径使用其 Java Activity，与"原生宿主 + GameTextInput 输入法"的要求不符 |

## 后果
- 一个进程只能有一个 SDL 平台后端实例（`App` 单例），不影响多 Context。
- 平台一致性测试是新增后端的准入门槛。

## 验证
PoC-3 能力差异表；Phase 1 一致性测试。

**Phase 1 的进展（2026-12-04，详见 `docs/poc/results/phase0b-answered-by-phase1.md`）**：
- 决策 1–2 已按本 ADR 实现：自有 Platform API（RFC-0002）、SDL3 3.4.22 后端、host 后端。一致性测试（PLAT-02）在 Windows 与 Linux 的 X11、Wayland 上通过；App 模块和 Windows 模态循环里的实时调整尺寸建在它上面（RFC-0003）。
- 体积：hello-quad（App + GPU，静态链接 SDL3 与 D3D11、Vulkan 两个后端）的 x64 Release 可执行文件约 1.69 MB，见 `reports/` 中的基准报告。
- **PoC-3 的核心问题仍未回答**：真实输入法（微软拼音、搜狗、日语、韩语）、自定义标题栏与 Windows 11 贴靠布局、输入时间戳精度与 Win32 原生的对比（KI-025、KI-026）。是否增加 Win32 原生后端取决于这些结果，所以状态**保持 Proposed**，PoC-3 交接给后续开发者。
