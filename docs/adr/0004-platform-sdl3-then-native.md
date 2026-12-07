# ADR-0004: 平台层采用自有接口；桌面初期用 SDL3 后端，Android 自研，按需增加原生后端

- 状态：**Accepted**（2026-12-07，依据 PoC-3；见文末"PoC-3 后的决定"）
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
  - **结论建议**：基于上述 Windows 11 26300 预览版单屏模拟输入结果，**建议 Phase 2 维持 `sdl3` 桌面后端，暂不新增完整 `win32` 后端**（修补 KI-047，自定义标题栏采用轻量 Win32 `SetWindowSubclass`），保留按未覆盖项复测结果或总包体预算重开 `win32` 后端的触发条件。Claude 于 2026-12-07 采纳这条建议，见下节。

## PoC-3 后的决定（2026-12-07，Claude）

决策 2 里增加 `win32` 后端的条件没有触发。具体决定如下：

4. **Phase 2 桌面继续只用 `sdl3` 后端，不做完整的 `win32` 后端。**理由：
   - 输入法：设了 composition 提示以后，组合串、目标子句、提交、取消和候选窗跟随都与原生 IMM32 等价；
   - 标题栏：在 SDL 的 HWND 上加一个小的窗口子类就能拿到贴靠布局和 DWM 圆角；
   - 时间戳：原生 Win32 也一样受 15.6 ms 节拍量化，换后端没有收益；
   - 体积：SDL3 静态增量 1.34 MiB，在 `docs/performance/01-budget.md` §3 给 SDL3 估的 0.8–1.5 MB 之内。
5. **`sdl3` 后端打开内联组合**（KI-047，现在就修，不等 UI）：
   - 创建窗口前设置 `SDL_HINT_IME_IMPLEMENTED_UI="composition"`，组合串由 Lunivect 自己的文本控件画；
   - `SDL_SetTextInputArea` 传真实的光标偏移，不再写死 0；
   - 一致性测试补"多字提交是一个 `TEXT_INPUT`"和"有 `TEXT_EDITING`"两项（注入测试做不到的，在 KNOWN_ISSUES 里写明）。
6. **Windows 的自定义标题栏放在 `sdl3` 后端里**（`src/platform/`），做法与 PoC-3 场景 3 一样：
   - 给 SDL 的 HWND 加子类，处理 `WM_NCCALCSIZE` 和 `WM_NCHITTEST`，按钮区返回 `HTMAXBUTTON`、`HTMINBUTTON`、`HTCLOSE`；
   - 缩放边宽取 `max(SM_CXFRAME + SM_CXPADDEDBORDER, 8 DIP)`；
   - 去掉边框后按期望的客户区大小重新 `SetWindowPos`。
   - 由谁声明标题栏、按钮区域的公共接口，放进 RFC-03 的 App 增补：区域由 UI 决定，Platform 只负责命中测试。macOS 和 Linux 先用 SDL 的命中测试。
7. **精确的输入时间戳不靠窗口层**：窗口事件沿用 SDL 的时间戳。音游一类需要亚毫秒判定的场景（PoC-8），走单独的 Raw Input / HID 线程，用 QPC 打时间戳，与用哪个窗口后端无关。
8. **出现以下任一情况时，重新评估 `win32` 后端**：
   - 在正式版 Windows 11（如 24H2 26100）上，或用微软拼音、搜狗、微软韩语复测，出现 composition 提示加子类解决不了的问题；
   - 多屏或系统缩放切换时，出现 SDL 修不了的 DPI 缺陷；
   - 基础程序超过 3 MB 包体预算，并且 SDL3 是最大的可拿掉的部分；
   - 需要 IMM32 桥接给不了的 TSF 能力，例如重新转换。

上面这些复测项都还是 not tested，跟踪在 KI-025。纯 SDL 命中测试在 26300 预览版上也弹出贴靠布局，这个现象要在正式版上复核；在那之前，决策 6 仍按子类化做，不依赖它。

## 修订

- 2026-12-07：Proposed → Accepted（依据 PoC-3，PR #73），补充决策 4–8。
