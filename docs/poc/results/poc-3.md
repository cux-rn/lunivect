# PoC-3 结果：平台层（SDL3 3.4.22 vs 最小原生 Win32）

> 状态：**in progress**（2026-12-07 · Neon。源码核查、Release 静态体积与自动化时间戳基准已完成；真实输入法、自定义标题栏与 Windows 11 贴靠布局、每显示器 DPI 切换待负责人本机交互实测后补全并定稿 ADR-0004。）
> 对应计划：`docs/poc/01-poc-plan.md`（PoC-3）、`docs/adr/0004-platform-sdl3-then-native.md`、`KNOWN_ISSUES.md`（KI-025、KI-026）。
> PoC 代码与原始数据：`poc/3-platform/`、`poc/3-platform/data/`。

---

## 1. 测试环境与样本

- **操作系统**：Windows 11 x64（系统计时器分辨率经 `NtQueryTimerResolution` 实测：`min = 15.6250 ms`、`max = 0.5000 ms`、`current = 1.0000 ms`）。
- **编译器与构建配置**：`win-msvc-release`（MSVC 19.44 x64 Release，`/O2 /MD`，静态链接 `SDL3::SDL3-static` 3.4.22，未开 LTO）；同时在 `win-clang-debug` 下完成零警告编译验证。
- **SDL3 子系统配置**：与 Lunivect 正式构建完全一致（`third_party/CMakeLists.txt`：`SDL_VIDEO=ON`、`SDL_POWER=ON`、`SDL_DIALOG=ON`、`SDL_TRAY=ON`，其余 `AUDIO/RENDER/GPU/JOYSTICK/HAPTIC/HIDAPI/CAMERA/SENSOR` 全部关闭）。
- **对照程序**：`poc3_win32.exe` 与 `poc3_sdl3.exe` 共享同一套 32-bit BGRA GDI 界面（`poc/3-platform/poc3_common.h`），不含 GPU 渲染器或外部字体库，以便纯净隔离平台层开销。

---

## 2. SDL3 3.4.22 Windows 后端源码核查结论

对仓库内 `third_party/SDL3/src/video/windows/` 与 `src/platform/backend_sdl3.c` 的直接核查得出三项确定事实：

### 2.1 输入法机制（`SDL_windowskeyboard.c`）

- SDL3 3.4.22 在 Windows 上底层走 **IMM32**（`ImmGetContext`、`ImmSetCompositionWindow(CFS_RECT)`、`ImmSetCandidateWindow(CFS_EXCLUDE)`、`ImmGetCompositionStringW`），不直接使用 TSF（`ITfTextStoreACP`）；现代 TSF 输入法（微软拼音/日语/韩语）通过 Windows 的 CUAS（Cicero Unaware Application Support）桥接到 IMM32。
- **发现当前 `backend_sdl3.c` 的关键缺口**：`SDL_windowskeyboard.c:393–408` 在 `IME_Init` 中检查 `SDL_HINT_IME_IMPLEMENTED_UI`。**未设置该 hint 时（默认情况）**，`ime_internal_composition == false`，SDL3 **不会**拦截 `WM_IME_STARTCOMPOSITION`/`WM_IME_COMPOSITION`/`WM_IME_ENDCOMPOSITION`，因此**不会向应用发送任何 `SDL_EVENT_TEXT_EDITING` 事件**（系统改为自己绘制浮动组合框，只在提交时送出 `SDL_EVENT_TEXT_INPUT`）。
  - 当前 `src/platform/backend_sdl3.c` **没有**设置 `SDL_HINT_IME_IMPLEMENTED_UI`，且 `backend_sdl3.c:619` 调用 `SDL_SetTextInputArea(win, &r, 0)` 时 `cursor` 硬编码为 `0`。
  - 只要在 `SDL_Init` / `SDL_StartTextInput` 前设置 `SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition")`，SDL3 就会拦截组合消息并发送 `SDL_EVENT_TEXT_EDITING`（含 `start`/`length`），同时继续由系统绘制候选窗并用 `SDL_SetTextInputArea(win, &rect, cursor_offset)` 定位候选窗。
  - 这条行为将在场景 2/3（`--ime-hint=composition`）与场景 4（`--ime-hint=none`）的负责人交互实测中直接验证。

### 2.2 自定义标题栏与 Windows 11 贴靠布局（`SDL_windowsevents.c`）

- `SDL_HitTestResult` 枚举仅包含 `NORMAL`、`DRAGGABLE`（映射到 `HTCAPTION`）与 8 个 `RESIZE_*` 方向（`HTTOPLEFT`..`HTLEFT`），**没有 `HTMAXBUTTON`**。
- 因此，仅靠纯 SDL3 API（`SDL_WINDOW_BORDERLESS | SDL_WINDOW_RESIZABLE` + `SDL_SetWindowHitTest`）无法在自定义最大化按钮上返回 `HTMAXBUTTON`，也就**无法触发 Windows 11 贴靠布局（Snap Layouts）浮出菜单**；且 `SDL_SetWindowsMessageHook` 回调仅返回 `bool`，不能替 `WM_NCHITTEST` 指定自定义 `LRESULT`。
- **轻量折中方案（场景 3：`--titlebar=sdl-subclass`）**：通过 `SDL_PROP_WINDOW_WIN32_HWND_POINTER` 取出 `HWND`，在 Windows 上附加约 65 行 `SetWindowSubclass` 钩子处理 `WM_NCCALCSIZE`、`WM_NCHITTEST`（返回 `HTMAXBUTTON`/`HTMINBUTTON`/`HTCLOSE`/`HTCAPTION`/缩放边）、`WM_NCLBUTTONDOWN`/`WM_NCLBUTTONUP` 与 `DwmExtendFrameIntoClientArea({0,0,0,1})`。无需重写整套 Win32 后端即可验证能否获得原生贴靠布局、DWM 阴影与圆角（待场景 3 实测确认）。

### 2.3 输入时间戳来源（`SDL_windowsevents.c:150–186`）

- SDL3 的 `WIN_GetEventTimestamp()` 取自 Win32 `GetMessageTime()`（32 位毫秒整数），并通过滑动 `timestamp_offset` 映射到 `SDL_GetTicksNS()`（QPC 单调时钟，若超前于当前 QPC 则钳位）。
- 也就是说，SDL3 与标准 Win32 消息循环（`GetMessageTime()`）共享同一个底层时钟源。

---

## 3. 自动化实测结果

### 3.1 静态可执行文件体积（Release x64，原始数据：`poc/3-platform/data/sizes.json`）

| 指标 | `poc3_win32.exe` | `poc3_sdl3.exe` | 差值（SDL3 − Win32） |
|---|---:|---:|---:|
| PE 文件总大小 | 53,760 B（52.5 KiB） | 1,456,640 B（1,422.5 KiB / 1.39 MiB） | **+1,402,880 B（+1,370.0 KiB / +1.34 MiB）** |
| `.text`（代码段，virtual / raw） | 36,674 / 36,864 B | 1,126,418 / 1,126,912 B | +1,089,744 / +1,090,048 B |
| `.rdata`（只读数据，virtual / raw） | 12,182 / 12,288 B | 216,506 / 216,576 B | +204,324 / +204,288 B |
| `.data`（读写数据，virtual / raw） | 1,848 / 512 B | 44,280 / 34,304 B | +42,432 / +33,792 B |
| `.pdata`（异常展开表，virtual / raw） | 1,920 / 2,048 B | 70,788 / 71,168 B | +68,868 / +69,120 B |
| `.reloc`（重定位表，virtual / raw） | 88 / 512 B | 5,980 / 6,144 B | +5,892 / +5,632 B |

**体积结论**：即使已关闭 Audio/Render/GPU/Joystick/Haptic/Hidapi/Camera/Sensor 等子系统，静态链接 SDL3 3.4.22 在 MSVC Release（未开 LTO）下仍带来约 **1.34 MiB** 的固定增量（其中 `.text` 约 1.04 MiB、`.rdata` 约 200 KiB）。与 `docs/architecture/01-budget.md` §2 的“最小单窗口应用 ≤ 3 MB”相比，SDL3 单独占用约 45% 的总预算；后续加上 Render2D + Text（FreeType + HarfBuzz）后的总包体需在 Phase 2 体积基准中重点跟踪。

### 3.2 输入事件时间戳精度与主线程卡顿对比（原始数据：`timestamps_win32.json` / `timestamps_sdl3.json`）

方法：后台线程在精确记录发送时刻 `qpc_send_ns` 后通过 `PostMessageW(WM_KEYDOWN)` 注入事件，主线程收到事件后对比事件时间戳与 `qpc_send_ns`（经空闲启动期偏移校准）以及分发时刻 `qpc_dispatch_ns`：
- **Phase 0（稳态）**：每 ~3 ms 发送 1 次，共 100 次，主线程无卡顿；
- **Phase 1（主线程卡顿）**：发送间隔 ~30 ms，主线程每收到一包主动阻塞 22 ms，共 40 次，检验事件时间戳是否会被主线程卡顿污染。

| 指标（系统 `NtQueryTimerResolution` 当前值 = `1.0000 ms`） | Win32 `GetMessageTime()` | SDL3 3.4.22 `event.common.timestamp` |
|---|---:|---:|
| Phase 0（稳态 3 ms，N=100）绝对误差 P50 | 7.949 ms | 7.841 ms |
| Phase 0 绝对误差 P95 | 14.762 ms | 14.664 ms |
| Phase 0 绝对误差 Max | 15.191 ms | 14.976 ms |
| Phase 0 连续非零消息步进（min / max） | **15 ms / 16 ms** | **7 ms / 16 ms**（注 1） |
| Phase 1（22 ms 卡顿，N=40）绝对误差 P50 | 8.836 ms | 7.568 ms |
| Phase 1 绝对误差 P95 / Max | 14.032 / 14.717 ms | 14.778 / 15.657 ms |
| Phase 1 分发时刻 − 事件时间戳 P50 | 31.908 ms | 26.283 ms |

> 注 1：SDL3 出现 7 ms 非零步进是因为 `WIN_GetEventTimestamp()` 在 `timestamp > now` 时会对滑动 `timestamp_offset` 做一次钳位修正；主干步进依然为 15–16 ms。

**时间戳结论（关键发现）**：
1. **两者在同一条起跑线上**：标准 Win32 `GetMessageTime()` 与 SDL3 `event.common.timestamp` 都受 Windows 系统中断时钟节拍（**15.625 ms**）量化——即便系统当前计时器分辨率已提升到 `1.0000 ms`，`GetMessageTime()` 的最小步进仍固定为 **15–16 ms**，导致均匀分布的 ~8 ms P50 / ~15 ms Max 量化误差。
2. **主线程卡顿保护两者一致**：在 22 ms 主线程阻塞下，`dispatch − event_ts` 如实反映卡顿（~26–32 ms），而事件时间戳相对真实入队时刻的误差未随 22 ms 卡顿放大（仍停留在 ~15 ms 量化上限内）。
3. **对音游 / PoC-8 的意义**：**仅仅把 SDL3 换成普通 Win32 窗口循环（`GetMessageTime()`）并不能获得亚毫秒输入时间戳。** 音游高精度判定（Phase 4–5 PoC-8）需要独立的高优先级输入采集线程监听 Raw Input（`WM_INPUT`）或 HID，在消息/报告到达时直接打 `QueryPerformanceCounter()`——该路径与窗口层用 SDL3 还是 Win32 相互独立。

---

## 4. 能力差异表（交互项待负责人实测）

| 能力项 | 原生 Win32（场景 1） | 纯 SDL3（场景 2） | SDL3 + Win32 Subclass（场景 3） | SDL3 默认不设 IME hint（场景 4） |
|---|---|---|---|---|
| 静态二进制体积（Release x64） | 52.5 KiB | 1,422.5 KiB（+1.34 MiB） | 1,422.5 KiB（+1.34 MiB） | 1,422.5 KiB（+1.34 MiB） |
| 输入时间戳（默认窗口消息路径） | `GetMessageTime()`，15–16 ms 量化，抗主线程卡顿 | 同左（映射至 QPC），15–16 ms 量化，抗主线程卡顿 | 同左 | 同左 |
| 输入法：微软拼音（组合/跟随/提交/取消） | 待负责人实测 | 待负责人实测 | 待负责人实测 | 待负责人实测（预期无 `TEXT_EDITING`） |
| 输入法：搜狗拼音（如本机已装） | 待负责人实测 | 待负责人实测 | 待负责人实测 | 待负责人实测 |
| 输入法：微软日语 | 待负责人实测 | 待负责人实测 | 待负责人实测 | 待负责人实测 |
| 输入法：微软韩语 | 待负责人实测 | 待负责人实测 | 待负责人实测 | 待负责人实测 |
| 自定义标题栏：拖动 / 双击最大化 / 缩放 | 待负责人实测 | 待负责人实测 | 待负责人实测 | 不适用（系统标题栏） |
| Windows 11 贴靠布局（悬停最大化按钮） | 待负责人实测（已返回 `HTMAXBUTTON`） | 待负责人实测（预期不支持：无 `HTMAXBUTTON`） | 待负责人实测（子类化返回 `HTMAXBUTTON`） | 系统标题栏原生支持 |
| 每显示器 DPI 切换 | 待负责人实测 | 待负责人实测 | 待负责人实测 | 待负责人实测 |

---

## 5. 待负责人实测后的 ADR-0004 决策分支（草案）

等负责人完成 `poc/3-platform/README.md` §4 的 4 个场景交互验收后，按实测结果落定 ADR-0004：

- **分支 A（继续以 SDL3 为桌面主后端 + 两项定向补丁）**：如果场景 3 中微软拼音/搜狗/日/韩 IME 行为均达到预期，且 ~65 行 Win32 `SetWindowSubclass` 即可稳定触发 Windows 11 贴靠布局与 DWM 圆角/阴影，则 **Phase 2 不新增完整 Win32 后端**，只在 `src/platform/backend_sdl3.c` 补齐：
  1. 设置 `SDL_HINT_IME_IMPLEMENTED_UI = "composition"` 并把真实光标偏移传给 `SDL_SetTextInputArea`；
  2. 为自定义标题栏在 Windows 下接入最小 `SetWindowSubclass` 补齐 `HTMAXBUTTON`。
  体积增量（+1.34 MiB）在“不急于重写桌面平台层”的前提下记录到预算文档，音游高精度时间戳交由 Phase 4–5 独立 Raw Input/HID 线程处理。
- **分支 B（在 Windows 增加原生 Win32 后端）**：如果场景 2/3 在真实中文/日文/韩文 IME（尤其是搜狗拼音、候选窗跟随、取消或重转换）出现无法通过少量修补解决的缺陷，或 Win32 子类化与 SDL3 事件/DPI 缩放存在冲突，或 1.34 MiB 静态增量在合并 Text/Render2D 后超出 3 MB 预算，则修订 ADR-0004，排期新增 `win32` 平台后端（复用平台一致性测试门禁）。
