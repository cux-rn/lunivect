<!-- SPDX-License-Identifier: MIT -->

# PoC-3 · 平台层对比（SDL3 3.4.22 vs 最小原生 Win32）

> 对应计划：`docs/poc/01-poc-plan.md`（PoC-3）、`docs/adr/0004-platform-sdl3-then-native.md`、`KNOWN_ISSUES.md`（KI-025、KI-026）。
> 规则：本目录为 PoC 探针代码，**不得**被 `src/` 引用或复制。

## 1. 目标

在 Windows 11 上直接对照 **SDL3 3.4.22（静态链接，关闭未用子系统，与 Lunivect 相同配置）** 与 **最小原生 Win32** 在以下 5 项上的真实能力与代价，为 ADR-0004 是否增加 Win32 原生后端提供事实依据：

1. **输入法（IME）**：微软拼音、搜狗拼音（如本机已装）、微软日语、微软韩语——组合文本事件序列、光标/目标子句高亮、候选窗跟随光标、提交、取消；
2. **自定义标题栏**：拖动、双击最大化/还原、四边四角缩放、**Windows 11 贴靠布局（Snap Layouts）浮出菜单**（鼠标悬停自定义最大化按钮）；
3. **输入事件时间戳**：来源、粒度、主线程卡顿时的行为（`SDL_Event.common.timestamp` vs `GetMessageTime()` / Raw Input `WM_INPUT`）；
4. **静态体积**：相同最小界面下的 Release x64 PE 文件体积与各段拆解；
5. **每显示器 DPI 切换**：拖动到不同缩放显示器或切换系统缩放时的窗口与字体表现。

## 2. 程序与文件说明

| 文件 | 作用 |
|---|---|
| `poc3_common.h` | 两程序共用的 32-bit BGRA GDI 界面（36 DIP 自定义标题栏 `_`/`[]`/`X`、状态栏、可按 `F2` 在 3 个位置切换的 IME 输入框与下划线/目标子句/光标渲染、实时事件日志与文件落盘）、QPC 计时与时间戳基准报告输出 |
| `poc3_win32.cpp` | 最小原生 Win32 对照：`PER_MONITOR_AWARE_V2`、`WM_NCCALCSIZE=0` + `DwmExtendFrameIntoClientArea({0,0,0,1})` + `WM_NCHITTEST`（含 `HTMAXBUTTON`）、IMM32（`GCS_COMPSTR`/`GCS_COMPATTR`/`GCS_CURSORPOS`/`GCS_RESULTSTR` + `ImmSetCompositionWindow`/`ImmSetCandidateWindow`）、Raw Input（`WM_INPUT`）、`--bench-timestamps` |
| `poc3_sdl3.cpp` | SDL3 3.4.22 探针，支持 `--ime-hint=composition\|none`、`--titlebar=sdl\|sdl-subclass\|native`、`SDL_SetTextInputArea` 实时跟随、`SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED`、`--bench-timestamps` |
| `measure_poc3.py` | 自动化采集脚本：解析 Release x64 PE 各段体积并运行两程序的 `--bench-timestamps`，写出 `data/*.json` |
| `run_interactive.ps1` | Windows 交互验收一键启动脚本（依次或按编号启动 4 个测试场景并落盘日志到 `build/poc3-logs/`） |
| `data/` | 自动化采集的原始 JSON 数据（`sizes.json`、`timestamps_win32.json`、`timestamps_sdl3.json`） |

## 3. 构建与自动化测量

```powershell
cmake --preset win-msvc-release -DLNV_BUILD_POC=ON
cmake --build build/win-msvc-release --target poc3_win32 poc3_sdl3
python poc/3-platform/measure_poc3.py --build-dir build/win-msvc-release
```

## 4. 负责人交互验收步骤（Windows 11 默认桌面）

因为自动化运行环境位于隔离桌面（KI-035），真实输入法、自定义标题栏与 Windows 11 贴靠布局需要在本机默认桌面交互测试。

运行一键脚本（或逐个运行，日志自动写入 `build/poc3-logs/`）：

```powershell
.\poc\3-platform\run_interactive.ps1
# 或单独运行某个场景（1..4）：
.\poc\3-platform\run_interactive.ps1 -Scenario 3
```

四个场景说明：

| 编号 | 程序与参数 | 测什么 |
|---|---|---|
| **1** | `poc3_win32.exe` | 原生 Win32 基线（自定义标题栏 + `HTMAXBUTTON` 贴靠布局 + IMM32 内联组合 + Raw Input） |
| **2** | `poc3_sdl3.exe --titlebar=sdl --ime-hint=composition` | 纯 SDL3 `SDL_SetWindowHitTest` 自定义标题栏 + 开启 `SDL_HINT_IME_IMPLEMENTED_UI=composition` |
| **3** | `poc3_sdl3.exe --titlebar=sdl-subclass --ime-hint=composition` | SDL3 + ~65 行 Win32 `SetWindowSubclass`（补齐 `WM_NCCALCSIZE` 与 `HTMAXBUTTON`）+ `composition` |
| **4** | `poc3_sdl3.exe --titlebar=native --ime-hint=none` | SDL3 默认行为（不设 `IME_IMPLEMENTED_UI`，与当前 `src/platform/backend_sdl3.c` 一致），用于直观对照组合事件是否缺失 |

### 每个场景的验收清单

界面快捷键：`F2` 切换输入框位置（左上 / 右中 / 下偏右，验证候选窗跟随）、`F3` 清空文本与日志、`F4` 立即刷盘日志。

1. **输入法（依次切换本机已安装的：微软拼音、搜狗拼音（如有）、微软日语、微软韩语）**：
   - 在输入框位置 0 打字进入组合态：
     - 窗口内输入框是否显示内联组合串（虚线下划线 + 目标子句粗下划线）？还是弹出了系统浮动组合窗？
     - 系统候选窗是否紧贴输入框光标下方，且不遮挡正在输入的组合串？
     - 按 `Space`/选词提交，确认底部事件日志记录了 `IME_START` → `IME_COMP` → `IME_COMMIT` → `IME_END`（或 SDL3 对应的 `TEXT_EDITING` / `TEXT_INPUT`）；
     - 再次进入组合态后按 `Esc` 取消，确认组合串清空且日志无残留脏文本。
   - 按 `F2` 把输入框移到位置 1（右中）和位置 2（下偏右），各重新打字一次，观察候选窗是否立即跟随到新位置。
   - 场景 4（默认不设 `IME_IMPLEMENTED_UI`）重点确认：输入框内是否收不到任何 `TEXT_EDITING` 事件、仅在最终提交时收到 `TEXT_INPUT`。
2. **自定义标题栏（场景 1、2、3）**：
   - 按住顶部蓝色标题栏拖动窗口；
   - 双击标题栏最大化 / 还原；
   - 拖动四边和四角调整尺寸；
   - **Windows 11 贴靠布局**：把鼠标停在右上角 `[]` 最大化按钮上约 0.5–1 秒，观察是否弹出 Windows 11 Snap Layouts 浮出菜单，且点击其中任意分屏格能正常贴靠；
   - 观察窗口阴影、圆角、最大化时内容是否超出屏幕边缘。
3. **每显示器 DPI 切换（如有双屏不同缩放，或在系统设置中临时切换缩放比例）**：
   - 拖动窗口到另一缩放显示器（或更改缩放），观察顶部状态栏 `DPI=...` 数值更新、界面清晰度与输入法候选窗位置是否依然准确。
4. **真实输入时间戳观察（场景 1 与 3）**：
   - 正常快速按键与快速画圈移动鼠标，观察顶部状态栏 `msg_dt` / `raw_dt`（场景 1）与 `evt_dt` / `disp-evt`（场景 3）。

验收完成后，可将结果和 `build/poc3-logs/*.log` 反馈给开发者，写入 `docs/poc/results/poc-3.md` 并更新 ADR-0004。

## 5. 实测结论与原始数据

- 完整报告与能力差异表：`docs/poc/results/poc-3.md`（限定条件：**Windows 11 26300 预览版、单屏、模拟输入**；未覆盖项均标 `not tested`）；
- ADR 更新：`docs/adr/0004-platform-sdl3-then-native.md`；
- 原始数据：`poc/3-platform/data/{sizes.json, timestamps_win32.json, timestamps_sdl3.json, interactive_{1..4}_*.log}`。
