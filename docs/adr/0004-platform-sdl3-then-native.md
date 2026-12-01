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
