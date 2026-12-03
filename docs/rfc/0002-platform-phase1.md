# RFC-0002: Platform 模块 Phase 1 API 与 Core 事件结构

- 状态：Accepted（2026-12-03）
- 作者：Claude
- 审查者：负责人按 2026-12-01 的长期决定采纳架构师方案（DECISIONS.md）；非作者技术复核待 T0-REVIEW
- 关联任务 / ADR：T1-PLAT-01、T1-PLAT-02；ADR-0004；10-platform；04-modules §1

## 动机

10-platform §5 是草案，与模块划分有三处冲突，要在实现前定下来：

1. 草案的 `lnv_window_create(LnvApp *app, …)` 依赖 App，而 App（T1-APP-01）依赖 Platform。04-modules 还规定 `lnv_window_*` 属于 App（窗口 + 交换链 + 帧调度）。
2. 草案把后端 SPI 放在公共头文件 `backend/platform.h`；Phase 1 没有树外平台后端的需求，公开 SPI 只会增加要冻结的面。
3. `LnvEvent` 要放在 Core（UI 不依赖 Platform，04-modules），但草案只给了外形。

## 详细设计

### 1. 命名

- Platform 的全部函数用 `lnv_platform_*` 前缀，窗口对象叫 `LnvPlatformWindow`。
- `lnv_window_*` 与 `LnvWindow` 留给 App：App 的窗口包含一个平台窗口、一个交换链和调度状态。
- 平台对象 `LnvPlatform` 由 `lnv_platform_create(ctx, desc)` 创建，一个进程最多一个 SDL3 平台（SDL 是进程级状态，10-platform §4.2）。

### 2. Core：`lunivect/core/event.h`

- `LnvEvent { type, window_id, timestamp_ns, union { key, text, editing, pointer, window, drop, dialog, user } }`。
- `timestamp_ns` 用 `lnv_time_now_ns` 的时钟。每个后端在能力查询里声明时间戳的来源（`LNV_EVENT_TIME_*`：操作系统事件时间、后端接收时间、宿主提供）。
- 事件里的字符串（文本输入、组合文本、拖放路径、对话框结果）归平台所有，**到下一次 poll/wait 调用前有效**。
- 按键：
  - `key` 是布局相关的键码：可打印键是小写 Unicode 码点，其他键是 `0x40000000 | scancode`（与 USB HID、SDL 的约定相同）。
  - `scancode` 是物理位置（USB HID usage）。
  - 外加修饰键位掩码和自动重复标志。
- 指针：鼠标、触摸、笔统一为 `LnvPointerEvent`，含类型、ID、按钮与按钮掩码、坐标（窗口内，DIP）、滚轮、压力。
- 用户事件：`LNV_EVENT_USER` 起的类型号留给应用，跨线程唤醒用 `lnv_platform_wake`。

### 3. Platform：`lunivect/platform.h`

| 分组 | 函数 |
|---|---|
| 生命周期 | `lnv_platform_create`、`lnv_platform_destroy`、`lnv_platform_caps`（后端名、时间戳来源、各能力是否可用） |
| 事件 | `lnv_platform_poll_event`、`lnv_platform_wait_event(timeout_ns)`、`lnv_platform_wake`（任意线程）、`lnv_platform_push_event`（宿主后端送事件；测试注入） |
| 窗口 | `lnv_platform_window_create/destroy`、`_id`、`_size`（DIP）、`_pixel_size`、`_content_scale`、`_set_title`、`_set_size`、`_show`、`_hide`、`_set_fullscreen`、`_native_surface`、`_set_text_input(enabled, caret_rect_dip)`、`_set_cursor`、`lnv_platform_window_from_id` |
| 剪贴板 | `lnv_platform_clipboard_set_text`、`lnv_platform_clipboard_get_text(LnvStrBuf *)` |
| 文件对话框 | `lnv_platform_show_file_dialog(desc)`：异步，结果以 `LNV_EVENT_FILE_DIALOG` 事件送达，带调用方的 `request_id` |
| 显示器 | `lnv_platform_display_count`、`lnv_platform_display_info(index)`（名称、DIP 边界、内容缩放、刷新率） |
| 主题 | `lnv_platform_system_theme`（亮/暗/未知） |

- 坐标与尺寸一律用 DIP（逻辑像素）；`content_scale` = 物理像素 / DIP。
- 线程：除 `lnv_platform_wake` 外都在创建平台的线程上调用（SDL 要求视频在主线程）。
- 缺少某能力的后端返回 `LNV_ERR_UNSUPPORTED`，并在 `LnvPlatformCaps` 里如实报告。

### 4. 后端

- **SDL3**（Windows、macOS、Linux 的 X11 与 Wayland）：完整实现上表。
- **host**（嵌入模式，所有平台）：
  - 不调用任何操作系统 API。窗口包装宿主给的 `LnvNativeSurface` 和尺寸；事件由宿主 `lnv_platform_push_event` 送入。
  - 窗口事件（尺寸、缩放）同时更新窗口状态。
  - 剪贴板、光标、输入法位置通过 `LnvPlatformDesc::host` 回调交给宿主，没给回调就是 `LNV_ERR_UNSUPPORTED`。
- **后端 SPI** 留在 `src/platform/platform_internal.h`，Phase 1 不公开。以后要支持树外后端时，再写 RFC 公开。

## 兼容性

新模块与新头文件，无既有 API 受影响。10-platform §5 草案按本 RFC 更新。

## 备选方案

1. **按草案用 `lnv_window_*`，App 再包一层**：两层同名前缀容易混淆，App 的窗口与平台窗口生命周期不同（交换链、调度）。
2. **公开 SPI**：留给以后，等有树外后端（如 Win32 原生后端，ADR-0004）时再定。
3. **事件字符串按值内嵌**（固定长度数组）：输入法提交和拖放路径可以很长，截断不可接受；按指针 + 生命周期规则更通用。

## 测试计划

- 单元测试（host 后端，所有平台包括 Android）：事件队列与字符串生命周期、窗口状态随事件更新、宿主回调、参数校验、唤醒。
- 一致性测试（T1-PLAT-02，`tests/conformance/platform/`，SDL3 后端）：
  - 窗口创建销毁 1000 次无泄漏；
  - DPI 与尺寸查询；
  - 用 `SDL_PushEvent` 注入的键盘、文本、组合、鼠标、拖放序列按预期转换；
  - 剪贴板往返；
  - 唤醒与超时。
- CI：Windows；Linux 分别在 Xvfb（X11）和 weston headless（Wayland）下运行。

## 未决问题

- 自定义标题栏、托盘、通知（Phase 2–5）。
- 手柄事件（Game2D）。
- 输入法候选窗与重新转换的完整性（PoC-3 的问题，交接）。
