# 10 · Platform 平台抽象

> 状态：Phase 0 草案 · 2026-12-01 · 对应决策：ADR-0004

## 1. 结构

```
Lunivect::Platform（公共 API：lnv_window_*、lnv_display_*、lnv_clipboard_*、…）
        │
        ▼ 后端 SPI（include/lunivect/backend/platform.h，函数表 LnvPlatformBackend）
 ┌──────────────┬──────────────┬────────────────┬──────────────────┐
 │ sdl3 后端     │ host 后端     │ android 后端    │ win32 后端（候选） │
 │ Win/mac/Linux│ Embedded      │ GameActivity   │ PoC-3 决定        │
 └──────────────┴──────────────┴────────────────┴──────────────────┘
```

- 后端以函数表注册：`create_window`、`poll_events`、`wait_events(deadline)`、`set_text_input_area`、`clipboard_get/set`、`show_file_dialog`、…；缺失能力的函数指针为 NULL，公共 API 返回 `LNV_ERR_UNSUPPORTED`，并在能力查询中如实报告。
- `host` 后端不调用任何操作系统 API：事件由宿主推送，原生句柄由宿主提供，剪贴板/光标等通过 `LnvUiHostServices` 回调宿主。

## 2. 路线比较（任务书 §10）

| 维度 | A. 初期 SDL3 | B. 完全自研 | C. SDL3 起步 + 按需原生（**推荐**） |
|---|---|---|---|
| 性能 | 事件路径多一层转换，开销可忽略；输入时间戳精度取决于 SDL 实现 | 最佳可控 | 同 A，瓶颈处替换 |
| 依赖体积 | SDL3 精简静态约 1 MB 量级（**估计**，PoC-3 实测） | 最小 | 同 A，可在 Windows 上去除 |
| 兼容性 | SDL 社区已处理大量窗口管理器/输入法/驱动怪癖 | 需自己踩坑，Linux 尤甚 | 继承 SDL 的兼容性积累 |
| 维护成本 | 低 | 很高（6 个平台） | 低→中 |
| 实现风险 | 低；但受制于 SDL 的设计边界（见 §4） | 高 | 低，边界问题有退路 |
| 嵌入模式 | 不适用（嵌入不用 SDL） | 不适用 | `host` 后端独立解决 |

**结论**：C。理由不是"自研不好"，而是把自研投入放在 SDL 确实无法满足的点上。

## 3. 能力清单与实现来源

| 能力 | SDL3 后端 | 原生补充 | 备注 |
|---|---|---|---|
| 窗口、多窗口、多显示器、全屏 | ✓ | — | |
| 高 DPI / 每显示器 DPI | ✓（像素密度 + 显示缩放） | — | Windows 需 Per-Monitor V2 清单 |
| 原生标题栏 | ✓ | Windows 深色标题栏/背景材质：`DwmSetWindowAttribute`（扩展 API） | 平台扩展头文件提供 |
| 自定义标题栏 | ✓（`SDL_SetWindowHitTest`） | Windows 11 贴靠布局（Snap Layouts）需要在 `WM_NCHITTEST` 返回 `HTMAXBUTTON`，SDL 命中测试枚举是否支持**待 PoC-3 核实** | 不支持则原生 Win32 后端加分 |
| 键盘、鼠标、触屏、笔 | ✓ | — | 统一为 `LnvPointerEvent`（类型、ID、压力、倾斜） |
| 手柄 | ✓ | Android：GameActivity 生态的游戏控制器库 | |
| 输入法 | ✓（文本编辑事件 + `SDL_SetTextInputArea`） | Windows TSF 的完整性、候选窗定位、重新转换（reconversion）**待 PoC-3 实测** | 输入法是 PoC-3 的核心测试项 |
| 剪贴板（文本、图片、自定义 MIME） | ✓ | — | |
| 文件拖放 | ✓ | — | |
| 文件选择器 | ✓（SDL 3.2.0 起） | — | 已核验 |
| 系统托盘 | ✓（SDL 3.2.0 起，`SDL_CreateTray`） | — | 已核验 |
| 系统通知 | ✗ | Windows Toast（需 AppUserModelID）、macOS `UNUserNotificationCenter`（需应用包）、Linux `org.freedesktop.Notifications`（D-Bus） | 自研，Phase 5 |
| 系统主题（明暗、强调色、高对比度） | 明暗 ✓（`SDL_GetSystemTheme`） | 强调色、高对比度、减少动画偏好：原生查询 | |
| 平台生命周期 | 桌面 ✓ | Android：自研后端 | |
| 原生句柄导出 | ✓（窗口属性） | — | `lnv_window_native_surface()` 供 GPU 使用 |

SDL 文档来源：`SDL_CreateTray`、`SDL_ShowOpenFileDialog` 均标注 "available since SDL 3.2.0"（<https://wiki.libsdl.org/SDL3/SDL_CreateTray>，<https://wiki.libsdl.org/SDL3/SDL_ShowOpenFileDialog>）；`SDL_CreateWindowWithProperties` 支持包装已有 HWND/X11 窗口（<https://wiki.libsdl.org/SDL3/SDL_CreateWindowWithProperties>）。

## 4. SDL3 的已知设计边界（需由 Lunivect 自行处理或替换）

1. SDL 的 Android 路径使用自带 Java `SDLActivity`——Lunivect Android 不用 SDL（见 R-12）。
2. SDL 以进程级状态初始化（`SDL_Init`），与"多 Context"不冲突（Context 不持有平台），但一个进程只能有一个 SDL 平台后端实例。
3. 系统通知、强调色、无障碍不在 SDL 范围内。
4. 输入事件时间戳的来源与精度依平台实现而定——音游输入延迟测量（PoC-8）要求每个平台报告时间戳来源。

## 5. 公共 API

**实现（T1-PLAT-01，2026-12-03）**：最终 API 见 RFC-0002 与 `include/lunivect/platform.h`、`include/lunivect/core/event.h`。下面的草案保留作背景，与实现的差别：
- Platform 用 `lnv_platform_*` 前缀和 `LnvPlatformWindow`，`lnv_window_*` 留给 App（04-modules）；
- 后端 SPI 在 `src/platform/platform_internal.h`，Phase 1 不公开；
- 窗口状态（尺寸、缩放）随事件交付更新；事件里的字符串到下一次 poll/wait 前有效；
- SDL3 后端的事件时间戳是 SDL 接收时间，映射到 `lnv_time_now_ns`（`LNV_EVENT_TIME_RECEIVED`）。

### 5.1 草案（2026-12-01）

```c
typedef struct LnvWindowDesc {
    uint32_t    size;
    const char *title;              /* UTF-8 */
    int32_t     width, height;      /* 逻辑像素（DIP） */
    uint32_t    flags;              /* LNV_WINDOW_RESIZABLE | HIDDEN | BORDERLESS | CUSTOM_TITLEBAR | HIGH_PIXEL_DENSITY | TRANSPARENT */
    LnvWindow  *parent;             /* 可选：模态/工具窗口 */
    LnvDisplayId display;           /* 0 = 默认 */
} LnvWindowDesc;

LNV_API LnvResult lnv_window_create(LnvApp *app, const LnvWindowDesc *desc, LnvWindow **out_window); /* [main-thread] */
LNV_API void      lnv_window_destroy(LnvWindow *window);
LNV_API LnvResult lnv_window_native_surface(LnvWindow *window, LnvNativeSurface *out_surface);
LNV_API float     lnv_window_content_scale(const LnvWindow *window);  /* DIP → 物理像素 */
LNV_API LnvResult lnv_window_set_text_input(LnvWindow *window, bool enabled, LnvRect caret_rect_dip);
```

事件统一为 `LnvEvent`（定义在 Core）：

```c
typedef struct LnvEvent {
    uint32_t type;          /* LNV_EVENT_POINTER_DOWN / KEY_DOWN / TEXT_INPUT / TEXT_EDITING / WINDOW_RESIZED / ... */
    uint32_t window_id;
    int64_t  timestamp_ns;  /* 系统单调时钟；来源由平台后端声明（OS 事件时间 / 接收时间） */
    union { LnvPointerEvent pointer; LnvKeyEvent key; LnvTextEvent text; LnvTextEditingEvent editing;
            LnvWindowEvent window; LnvDropEvent drop; LnvGamepadEvent gamepad; LnvLifecycleEvent lifecycle; };
} LnvEvent;
```

## 6. 原生能力扩展

统一 API 之外提供平台扩展头文件，而不是为了统一舍弃平台特性：

- `lunivect/platform_win32.h`：取 HWND、设置 DWM 背景材质与深色标题栏、任务栏进度、跳转列表。
- `lunivect/platform_macos.h`：取 NSWindow、标题栏透明、全尺寸内容视图、Dock 菜单。
- `lunivect/platform_android.h`：取 `ANativeActivity`/`GameActivity`、JNI 环境、insets。

扩展函数在其他平台上**不声明**（编译期隔离），而不是声明后返回错误。

## 7. 生命周期

| 事件 | 桌面 | Android / iOS |
|---|---|---|
| 退出请求 | `LNV_EVENT_QUIT_REQUESTED`（可取消） | — |
| 会话结束/关机 | `LNV_EVENT_TERMINATING`（不可取消，限时保存） | 同 |
| 进入后台 | 最小化/遮挡：降低到按需渲染 | `LNV_EVENT_WILL_ENTER_BACKGROUND`：停止渲染、暂停音频（应用可配置后台播放） |
| Surface 丢失 | — | `LNV_EVENT_SURFACE_DESTROYED`：回调返回前销毁交换链 |
| 低内存 | — | `LNV_EVENT_LOW_MEMORY`：清理字形图集、图片缓存 |

## 8. 平台一致性测试

`tests/conformance/platform/`：同一组脚本化测试在每个后端上运行（创建/销毁窗口 1000 次无泄漏、DPI 切换后布局正确、IME 组合事件序列、剪贴板往返、拖放、全屏切换）。新后端合入前必须全部通过或在已知问题中登记例外。

**实现（T1-PLAT-02，2026-12-03）**：`tests/conformance/platform/test_platform_sdl3.c`，CTest 名 `conformance.platform`（标签 `conformance`）。
- 内容：
  - 能力与显示器；
  - 窗口创建销毁 1000 次（上下文对象数与 SDL 窗口数都归零）；
  - DIP/像素/缩放与原生句柄；
  - 用 `SDL_PushEvent` 注入的键盘、组合、文本、鼠标、滚轮、触摸生成的鼠标事件（应丢弃）、拖放、关闭请求，核对转换结果；
  - 剪贴板往返（测试后恢复原内容）；
  - 等待超时与跨线程唤醒；
  - 文件对话框参数校验；
  - 在平台窗口上建 GPU 交换链并呈现 3 帧：Windows 用 D3D11，Linux 用 Vulkan，即 Xlib 与 Wayland surface。
- CI：
  - Windows 直接运行；
  - Linux 的两个普通构建分别在 Xvfb（`SDL_VIDEO_DRIVER=x11`）和 weston headless（`wayland`）下运行；
  - sanitizer 构建不跑（X11/Wayland/Mesa 没有插桩）。
- 没有显示器的机器用 `LNV_TEST_PLATFORM_OPTIONAL=1` 打印 SKIP。
- host 后端的公共层测试是 `platform.host`，所有平台都跑，包括 Android 真机。
- 未覆盖：真实输入法与交互式文件对话框（KI-025）、全屏切换（CI 的虚拟显示器上不可靠）。
