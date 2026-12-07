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
- **PoC-3 的结果（2026-12-07，详见 `docs/poc/results/poc-3.md`；全部实测限定于 Windows 11 26300 预览版、单屏 2560×1600 @150%、模拟输入）**：
  - **体积（Release x64，MSVC 19.44 未开 LTO）**：共享同一最小 GDI 界面时，`poc3_win32.exe` 52.5 KiB vs `poc3_sdl3.exe` 1,422.5 KiB，SDL3 3.4.22 静态增量 **+1.34 MiB**（`.text` +1.04 MiB、`.rdata` +200 KiB）。
  - **输入时间戳**：在系统当前计时器分辨率 1.0000 ms 下，Win32 `GetMessageTime()` 与 SDL3 `event.common.timestamp` **同样受 15–16 ms 中断节拍量化**（自动化 `PostMessageW` 稳态 P50 6.5 / 6.9 ms、Max 15.6 / 15.2 ms，22 ms 模拟卡顿均不污染入队时间；交互模拟输入 P50 5.2–9.0 ms、P95 15.1–16.7 ms）。仅将窗口层换为原生 Win32 `GetMessageTime()` 无法获得亚毫秒时间戳；音游判定（Phase 4–5 PoC-8）应由独立 Raw Input / HID 线程直接打 QPC，与窗口层正交。
  - **IME（手心第三方 TSF + 微软日语，模拟输入）**：设 `SDL_HINT_IME_IMPLEMENTED_UI="composition"` 后，SDL3 的内联组合串、目标子句范围、提交、取消与 3 位置候选窗跟随与原生 Win32 IMM32 等价；**不设该 hint（当前 `src/platform/backend_sdl3.c` 的状态）会收不到任何 `TEXT_EDITING`、且提交被拆成逐字 `TEXT_INPUT`（已登记 KI-047，待在 `backend_sdl3.c` 修复并传入真实 `cursor` 偏移）**。
  - **自定义标题栏与贴靠布局**：纯 SDL3 `SDL_SetWindowHitTest` 无 DWM 圆角（26300 预览版上悬停 `[]` 意外弹出贴靠布局，因源码无 `HTMAXBUTTON`，需在正式版 Windows 11 如 24H2 26100 上复核，不直接断言）；在 SDL3 `HWND` 上挂 ~65 行 Win32 `SetWindowSubclass`（`WM_NCCALCSIZE` + `HTMAXBUTTON`）可同时获得 DWM 圆角、工作区精确最大化与贴靠布局，无需重写整套 Win32 后端（需注意去边框后 `SetWindowPos` 重置初始客户区尺寸，且缩放边宽对齐 `SM_CXFRAME + SM_CXPADDEDBORDER`）。
  - **未覆盖项（`not tested`）**：正式版 Windows 11（如 24H2 26100）、微软拼音、搜狗拼音、微软韩语、多屏或系统缩放 DPI 切换、点击贴靠布局分屏格、交互式主线程卡顿下的时间戳、以及负责人真机键鼠验收。
  - **结论建议**：基于上述 Windows 11 26300 预览版单屏模拟输入结果，**建议 Phase 2 维持 `sdl3` 桌面后端，暂不新增完整 `win32` 后端**（修补 KI-047，自定义标题栏采用轻量 Win32 `SetWindowSubclass`），保留按未覆盖项复测结果或总包体预算重开 `win32` 后端的触发条件。状态维持 **Proposed**，待架构师/负责人审阅 PoC-3 PR 后决定是否转为 **Accepted**。
