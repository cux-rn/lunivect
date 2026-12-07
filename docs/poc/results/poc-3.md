# PoC-3 结果：平台层（SDL3 3.4.22 vs 最小原生 Win32）

> 状态：**done（受限范围：Windows 11 26300 预览版、单屏、模拟输入；未覆盖项均标 `not tested`）** · 2026-12-07 · Neon（自动化测量与代码修复）、Claude（通过 computer use 模拟输入完成 4 场景交互验收）。
> 对应计划：`docs/poc/01-poc-plan.md`（PoC-3）、`docs/adr/0004-platform-sdl3-then-native.md`、`KNOWN_ISSUES.md`（KI-025、KI-026、KI-047）。
> 探针代码与原始数据：`poc/3-platform/`、`poc/3-platform/data/`。
>
> **范围声明**：下文全部实测结论仅适用于 **Windows 11 26300 预览版、单屏（2560×1600 @150% / DPI 144）、模拟输入**（自动化基准为 `PostMessageW` 注入；交互验收为 computer use 模拟键鼠输入）。凡未覆盖项（正式版 Windows 11 如 24H2 26100、多屏/系统 DPI 切换、微软拼音、搜狗拼音、微软韩语、点击贴靠分屏格、真实手操作与交互式主线程卡顿时间戳等）均明确标注 **`not tested`**。

---

## 1. 测试环境与样本

- **操作系统**：Windows 11 10.0.26300（预览版，x64），单屏 `2560×1600 @150%`（DPI `144`）。
- **系统计时器分辨率**（`NtQueryTimerResolution` 实测）：`min = 15.6250 ms`、`max = 0.5000 ms`、`current = 1.0000 ms`。
- **本机已安装并测试的输入法**：
  - 手心输入法（第三方 TSF，HKL `0x08040804`）；
  - 微软日语 IME（HKL `0x04110411`）；
  - 微软拼音、搜狗拼音、微软韩语：本机未安装，**`not tested`**。
- **编译器与构建配置**：`win-msvc-release`（MSVC 19.44 x64 Release，`/O2 /MD`，静态链接 `SDL3::SDL3-static` 3.4.22，未开 LTO）；`win-clang-debug` 同步验证零警告编译。
- **SDL3 子系统配置**：与 Lunivect 正式构建完全一致（`third_party/CMakeLists.txt`：`SDL_VIDEO=ON`、`SDL_POWER=ON`、`SDL_DIALOG=ON`、`SDL_TRAY=ON`，其余 `AUDIO/RENDER/GPU/JOYSTICK/HAPTIC/HIDAPI/CAMERA/SENSOR` 全部关闭）。
- **对照程序**：`poc3_win32.exe` 与 `poc3_sdl3.exe` 共用 `poc/3-platform/poc3_common.h` 的 32-bit BGRA GDI 界面（不含 GPU 渲染器或外部字体库），用以隔离平台层本身的体积、IME、标题栏与时间戳行为。

---

## 2. SDL3 3.4.22 Windows 后端源码核查

对仓库内 `third_party/SDL3/src/video/windows/` 与 `src/platform/backend_sdl3.c` 的核查结论（代码事实，不依赖系统版本）：

1. **IME（`SDL_windowskeyboard.c:393–438, 752–818, 1139–1265`）**：
   - SDL3 3.4.22 在 Windows 上走 **IMM32**（`ImmGetContext`、`ImmSetCompositionWindow(CFS_RECT)`、`ImmSetCandidateWindow(CFS_EXCLUDE)`、`ImmGetCompositionStringW`），不直接使用 TSF；现代 TSF 输入法经 Windows CUAS 桥接到 IMM32。
   - 未设置 `SDL_HINT_IME_IMPLEMENTED_UI` 时，`ime_internal_composition == false`，SDL3 不拦截 `WM_IME_STARTCOMPOSITION`/`WM_IME_COMPOSITION`/`WM_IME_ENDCOMPOSITION`，不会发出 `SDL_EVENT_TEXT_EDITING`。
   - **当前 `src/platform/backend_sdl3.c` 的缺陷（已登记 KI-047）**：未设置 `SDL_HINT_IME_IMPLEMENTED_UI="composition"`，且 `backend_sdl3.c:619` 调用 `SDL_SetTextInputArea(win, &r, 0)` 时 `cursor` 硬编码为 `0`。
2. **自定义标题栏（`SDL_windowsevents.c:2308–2369`）**：
   - `SDL_HitTestResult` 仅包含 `NORMAL`、`DRAGGABLE`（`HTCAPTION`）与 8 个 `RESIZE_*` 方向，**不含 `HTMAXBUTTON`**；`SDL_SetWindowsMessageHook` 仅返回 `bool`，不能替 `WM_NCHITTEST` 返回自定义 `LRESULT`。
   - 因此跨 Windows 11 版本稳定支持 `HTMAXBUTTON` 与 DWM 圆角/阴影的已知确定做法，仍是在 `SDL_PROP_WINDOW_WIN32_HWND_POINTER` 对应的 `HWND` 上挂轻量 `SetWindowSubclass`（场景 3）。
3. **输入时间戳（`SDL_windowsevents.c:150–186`）**：
   - `WIN_GetEventTimestamp()` 读取 Win32 `GetMessageTime()`（32 位毫秒整数），通过滑动 `timestamp_offset` 映射到 `SDL_GetTicksNS()`（QPC 单调时钟，超前于当前 QPC 时钳位）。

---

## 3. 自动化实测结果（Windows 11 26300 预览版、单屏、模拟输入）

### 3.1 Release x64 静态体积（原始数据：`poc/3-platform/data/sizes.json`）

| 指标 | `poc3_win32.exe` | `poc3_sdl3.exe` | 差值（SDL3 − Win32） |
|---|---:|---:|---:|
| PE 文件总大小 | 53,760 B（52.5 KiB） | 1,456,640 B（1,422.5 KiB / 1.39 MiB） | **+1,402,880 B（+1,370.0 KiB / +1.34 MiB）** |
| `.text`（virtual / raw） | 36,834 / 36,864 B | 1,126,546 / 1,126,912 B | +1,089,712 / +1,090,048 B |
| `.rdata`（virtual / raw） | 12,230 / 12,288 B | 216,562 / 216,576 B | +204,332 / +204,288 B |
| `.data`（virtual / raw） | 1,848 / 512 B | 44,280 / 34,304 B | +42,432 / +33,792 B |
| `.pdata`（virtual / raw） | 1,944 / 2,048 B | 70,836 / 71,168 B | +68,892 / +69,120 B |
| `.reloc`（virtual / raw） | 88 / 512 B | 5,980 / 6,144 B | +5,892 / +5,632 B |

**体积结论（Windows 11 26300 预览版、MSVC 19.44 Release 未开 LTO）**：关闭全部未用子系统后，静态链接 SDL3 3.4.22 仍带来 **+1.34 MiB** 固定增量，约占 `docs/architecture/01-budget.md` §2（最小单窗口应用 ≤ 3 MB）的 45%。

### 3.2 自动化输入时间戳基准（原始数据：`timestamps_win32.json`、`timestamps_sdl3.json`）

方法：后台线程记录 `qpc_send_ns` 后通过 `PostMessageW(WM_KEYDOWN)` 模拟输入事件，主线程比对事件时间戳与入队时间（经启动校准）及分发时刻：
- **Phase 0（稳态）**：~3 ms 间隔 100 次，无卡顿；
- **Phase 1（自动化模拟主线程卡顿）**：~30 ms 间隔 40 次，主线程每包阻塞 22 ms。（注：真实硬件输入在主线程卡顿下的时间戳为 **`not tested`**。）

| 指标（系统 `NtQueryTimerResolution` 当前值 = `1.0000 ms`） | Win32 `GetMessageTime()` | SDL3 3.4.22 `event.common.timestamp` |
|---|---:|---:|
| Phase 0（稳态 3 ms，N=100）绝对误差 P50 | 6.502 ms | 6.907 ms |
| Phase 0 绝对误差 P95 / Max | 14.081 / 15.563 ms | 14.344 / 15.218 ms |
| Phase 0 连续非零消息步进（min / max） | **15 ms / 16 ms** | **3 ms / 16 ms**（注 1） |
| Phase 1（22 ms 模拟卡顿，N=40）绝对误差 P50 | 7.873 ms | 8.018 ms |
| Phase 1 绝对误差 P95 / Max | 14.071 / 15.055 ms | 15.268 / 15.568 ms |
| Phase 1 分发时刻 − 事件时间戳 P50 | 30.867 ms | 27.355 ms |

> 注 1：SDL3 偶尔出现小于 15 ms 的单次步进，源于 `WIN_GetEventTimestamp()` 在 `timestamp > now` 时对滑动 `timestamp_offset` 的钳位修正；主干跳变步进仍为 15–16 ms。

**时间戳结论（Windows 11 26300 预览版、单屏、模拟输入）**：
1. 自动化基准与下方 4 场交互模拟测试一致证实：即使系统计时器分辨率为 `1.0000 ms`，Win32 `GetMessageTime()` 与 SDL3 `event.common.timestamp` **同样受 15–16 ms 中断节拍量化**（交互实测 P50 差值 5.2–9.0 ms、P95 15.1–16.7 ms、最小非零步进 Win32 15 ms / SDL3 9–16 ms）。
2. 在自动化 22 ms 模拟卡顿下，两者都保留入队时间戳不被主线程卡顿线性污染。
3. **对 ADR-0004 与 PoC-8 的意义**：把 SDL3 换成普通 Win32 窗口消息循环（`GetMessageTime()`）**不能**换来亚毫秒时间戳；音游高精度判定（Phase 4–5 PoC-8）应由独立的高优先级 Raw Input / HID 线程在到达时直接打 `QueryPerformanceCounter()`，与窗口层后端正交。

---

## 4. 四场景交互验收结果（Windows 11 26300 预览版、单屏、模拟输入）

由 Claude 通过 computer use（模拟键鼠输入）在 Windows 11 10.0.26300 单屏 `2560×1600 @150%` 上完成，原始脱敏日志见 `poc/3-platform/data/interactive_{1..4}.log`。

### 4.1 场景 1：原生 Win32 基线（`poc3_win32.exe`，`interactive_1_win32_native.log`）

- **手心输入法（第三方 TSF，HKL `0x08040804`）**：
  - `GCS_COMPSTR` 始终为空格占位 `" "`（`cursor=1, lParam=0x1B8`），拼音绘制在输入法自有浮窗内；
  - 提交得到 `[IME RESULT] "你好" (bytes=6)` + `WM_IME_ENDCOMPOSITION`；
  - `Esc` 取消得到 `[IME EDIT] (cleared)` + `WM_IME_ENDCOMPOSITION`，无残留；
  - `F2` 切换 3 个输入框位置，候选窗均紧贴光标。
- **微软日语 IME（HKL `0x04110411`）**：
  - 内联组合串与光标准确（`"ｎ"` → `"に"` → … → `"にほんご"` `cursor=4`），空格转换后 `"日本語"` `cursor=0 sel_len=3` 并正确绘制粗下划线目标子句；
  - 回车提交 `[IME RESULT] "日本語" (bytes=9)` + `WM_IME_ENDCOMPOSITION`；预测候选窗跟随光标；
  - 注：新建窗口默认处于直接输入模式，需 `Alt+\`` 切平假名（Windows 系统行为）。
- **自定义标题栏**：拖动、双击最大化（客户区 `2560×1528`，正好匹配工作区）、还原、右下角缩放均正常；具备 DWM 圆角与阴影；悬停 `[]` 弹出 Windows 11 贴靠布局。**点击分屏格：`not tested`**（需要外壳授权，未批准）。
- **时间戳汇总（交互模拟输入）**：`events=981, min_msg_step_ms=15, p50_delta_ms=8.909, p95_delta_ms=15.857`。

### 4.2 场景 2：纯 SDL3 `SDL_SetWindowHitTest` + `IME_IMPLEMENTED_UI=composition`（`interactive_2_sdl3_hittest_comp.log`）

- **微软日语 IME**：`SDL_EVENT_TEXT_EDITING` 带完整内联组合串与 `start`；转换时 `start=0 length=3`；提交先发 `EDIT ""` 再发 `INPUT "日本語"`；`Esc` 发 `EDIT ""` 清空；3 个位置候选窗均跟随。
- **手心输入法**：`SDL_EVENT_TEXT_EDITING` 为空串 `""`（SDL3 剥离了手心的空格占位），提交 `INPUT "你好"`，候选窗跟随。
- **自定义标题栏**：拖动、双击最大化（`2560×1528`）、还原、缩放均正常；**窗口为直角，没有 DWM 圆角**。
- **意外观察（仅限 Windows 11 26300 预览版，需正式版复核）**：
  - 悬停 `[]` 同样稳定弹出了贴靠布局，悬停标题文字不弹；但 `poc3_sdl3.cpp` 按钮区返回的是 `SDL_HITTEST_NORMAL`，且仓库内 SDL3 3.4.22 源码不含 `HTMAXBUTTON`，推测是 **Windows 11 26300 预览版外壳的新行为**。
  - **结论约束**：在正式版 Windows 11（如 24H2 26100）复核之前，**既不直接下“纯 SDL 拿不到贴靠布局”的结论，也不假设正式版纯 SDL 一定能拿到贴靠布局**。另观察到贴靠布局菜单弹出时会遮住 `X` 关闭按钮，需先移开鼠标。
- **时间戳汇总（交互模拟输入）**：`events=897, min_msg_step_ms=9, p50_delta_ms=8.053, p95_delta_ms=15.076`。

### 4.3 场景 3：SDL3 + ~65 行 Win32 `SetWindowSubclass` + `composition`（`interactive_3_sdl3_subclass_comp.log`）

- **输入法**：手心与微软日语表现与场景 2 一致，3 个位置候选窗均跟随。
- **自定义标题栏**：悬停 `[]` 弹出贴靠布局；单击 `[]` 最大化到 `2560×1528` 且无越界；双击还原正常；**DWM 圆角正常**。
- **测出的 2 处 PoC 实现缺陷（已在后续提交修复，修复后交互行为标 `not tested`）**：
  1. **初始客户区偏大（`1462×1016` 而非 `1440×960`）**：原因是在 `SDL_CreateWindow` + `SDL_SetWindowSize` 按带系统边框的外框算完尺寸后才安装子类化，`WM_NCCALCSIZE=0` 去掉边框后原外框成了客户区。已在 `poc3_sdl3.cpp` 改为子类化并 `SWP_FRAMECHANGED` 时同步传入目标客户区尺寸 `SetWindowPos(hwnd, ..., want_w, want_h, SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED)`（修复后交互验证：`not tested`）。
  2. **缩放热区偏窄（6 DIP ≈ 9 物理像素）**：离边缘约 9 px 按下拖不动、需贴到 4 px 以内。已在 `poc3_sdl3.cpp` 与 `poc3_win32.cpp` 统一将缩放边宽改为 `max(SM_CXFRAME + SM_CXPADDEDBORDER, 8 DIP)`（150% DPI 下 12 px）并改用实时 `GetClientRect` 判定（修复后交互验证：`not tested`）。
- **时间戳汇总（交互模拟输入）**：`events=26, min_msg_step_ms=16, p50_delta_ms=5.157, p95_delta_ms=16.745`。

### 4.4 场景 4：SDL3 默认行为（不设 `IME_IMPLEMENTED_UI`，与当前 `src/platform/backend_sdl3.c` 一致，`interactive_4_sdl3_default_ime.log`）

- **确认严重 IME 缺陷（已登记 KI-047）**：
  - 全程**收不到任何 `SDL_EVENT_TEXT_EDITING`**；
  - 日语组合串由系统绘制在输入框左上角的小浮动窗里（小字号，非内联）；
  - **提交文本被拆成逐字的 `SDL_EVENT_TEXT_INPUT` 事件**：`"日"`、`"本"`、`"語"` 三条事件，`"你"`、`"好"` 两条事件；
  - 手心输入法候选窗仍能跟随光标。
- **其他观察**：模拟悬停下原生最大化按钮未弹出贴靠布局（不在验收清单内，需负责人肉眼实机复核，标 **`not tested`**）。
- **时间戳汇总（交互模拟输入）**：`events=11, min_msg_step_ms=15, p50_delta_ms=9.018, p95_delta_ms=15.884`。

---

## 5. 能力差异汇总表（Windows 11 26300 预览版、单屏、模拟输入）

| 能力项 | 场景 1：原生 Win32 | 场景 2：纯 SDL3 + `composition` | 场景 3：SDL3 + Win32 Subclass + `composition` | 场景 4：SDL3 默认（无 IME hint） |
|---|---|---|---|---|
| Release x64 静态体积 | 52.5 KiB | 1,422.5 KiB（+1.34 MiB） | 1,422.5 KiB（+1.34 MiB） | 1,422.5 KiB（+1.34 MiB） |
| 自动化时间戳（`PostMessageW` 稳态 / 22 ms 卡顿） | 15–16 ms 量化，抗卡顿 | 15–16 ms 量化（含偶发钳位步进），抗卡顿 | 同场景 2 | 同场景 2 |
| 交互模拟时间戳（无卡顿） | P50 8.9 ms / P95 15.9 ms / 步进 15 ms | P50 8.1 ms / P95 15.1 ms / 步进 9 ms | P50 5.2 ms / P95 16.7 ms / 步进 16 ms | P50 9.0 ms / P95 15.9 ms / 步进 15 ms |
| 交互式主线程卡顿时间戳 | `not tested` | `not tested` | `not tested` | `not tested` |
| IME：手心输入法（第三方 TSF） | 空格占位 + 正常提交/取消/3 位置跟随 | `EDIT ""` + 整串提交 + 3 位置跟随 | 同场景 2 | 无 `EDIT`、**逐字拆提交**、候选窗跟随 |
| IME：微软日语 | 完整内联组合/粗下划线/提交/取消/跟随 | 完整 `EDIT` 含 `start/len` + 整串提交/取消/跟随 | 同场景 2 | 无 `EDIT`（系统小浮窗）、**逐字拆提交** |
| IME：微软拼音 / 搜狗拼音 / 微软韩语 | `not tested` | `not tested` | `not tested` | `not tested` |
| 自定义标题栏：拖动 / 最大化(`2560×1528`) / 还原 / 缩放 | 通过 | 通过 | 通过（PoC 初版客户区多出边框与边宽偏窄已修复，复测 `not tested`） | 不适用（原生标题栏） |
| DWM 圆角与阴影 | 有圆角与阴影 | **直角无圆角** | 有圆角 | 原生标题栏 |
| Win11 贴靠布局（悬停 `[]`） | 弹出（26300 预览版模拟） | 26300 预览版意外弹出（正式版 24H2 `not tested`）；菜单会盖住 `X` | 弹出（显式 `HTMAXBUTTON`，26300 预览版模拟） | 模拟悬停未弹（肉眼复核 `not tested`） |
| Win11 贴靠布局（点击分屏格） | `not tested` | `not tested` | `not tested` | `not tested` |
| 每显示器 DPI 切换 / 系统缩放切换 | `not tested` | `not tested` | `not tested` | `not tested` |

---

## 6. 对 ADR-0004 与后续开发的结论与建议

> 以下结论基于 **Windows 11 26300 预览版、单屏、模拟输入** 的实测证据；未覆盖项（见 §5 中所有 `not tested`）构成复核边界。

1. **ADR-0004 建议：Phase 2 继续使用 `sdl3` 桌面后端，暂不新增完整 `win32` 原生后端**（由架构师/负责人审核后决定是否将 ADR-0004 转为 `Accepted`）：
   - **IME**：开启 `SDL_HINT_IME_IMPLEMENTED_UI="composition"` 后，SDL3 3.4.22 在微软日语与手心输入法上的组合串、目标子句范围、提交、取消与 3 位置候选窗跟随，均达到与原生 IMM32 等价的可用性；而**不设该 hint 会直接导致无 `TEXT_EDITING` 且提交被逐字拆分**（已登记 **KI-047**，应立即在 `src/platform/backend_sdl3.c` 修复并传入真实 `cursor` 偏移）。
   - **自定义标题栏**：纯 SDL3 `SDL_WINDOW_BORDERLESS` 缺少 DWM 圆角，且在正式版 Windows 11（如 24H2 26100）上 `HTMAXBUTTON` 贴靠布局行为 `not tested`；相比之下，在 `HWND` 上挂 ~65 行 Win32 `SetWindowSubclass`（场景 3）即可同时稳定获得 `HTMAXBUTTON` 贴靠布局、DWM 圆角与工作区精确最大化，无需重写整套 Win32 后端（落地时必须包含本次测出的两项注意点：去边框后 `SetWindowPos` 重置目标客户区尺寸、缩放边宽对齐 `SM_CXFRAME + SM_CXPADDEDBORDER`）。
   - **输入时间戳**：原生 Win32 `GetMessageTime()` 与 SDL3 同样存在 15–16 ms 中断节拍量化，换原生窗口循环不解决音游精度问题；高精度时间戳维持在 Phase 4–5（PoC-8）通过独立 Raw Input / HID 线程打 QPC 解决。
   - **体积代价**：静态链接 SDL3 3.4.22 带来 **+1.34 MiB** 固定开销，在当前预算内可接受，但需在 Phase 2 合并 Render2D + Text 后复核 3 MB 最小应用体积预算。
2. **明确保留的触发条件（何时重新评估 `win32` 原生后端）**：
   - 后续在负责人真机复测未覆盖项（微软拼音 / 搜狗拼音 / 微软韩语、双屏 Per-Monitor DPI 拖动切换、正式版 Windows 11 24H2 26100、真实键鼠与点击贴靠分屏格）时，若 SDL3 + 子类化方案出现无法以少量平台补丁解决的缺陷；或合并 Text/Render2D 后包体因 SDL3 1.34 MiB 基线而超标且无法通过裁剪/LTO 回到预算内。
